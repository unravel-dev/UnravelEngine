#include "content.h"
#include "files.h"
#include "keys.h"
#include "profile.h"

#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/assets/impl/asset_references.h>
#include <engine/defaults/engine_asset_keys.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <hpp/utility/for_each.hpp>
#include <reflection/reflection.h>
#include <logging/logging.h>

#include <algorithm>
#include <array>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <tuple>

namespace unravel::deployment
{
namespace
{
constexpr const char* PROJECT_SETTINGS_NAME = "Project Settings";
/// A file holding a zero byte in its first bytes is binary and has no references to read.
constexpr std::size_t TEXT_SNIFF_BYTES = 4096;
/// Larger text files are not read for references (logged): no asset file that references others comes
/// near it.
constexpr std::uintmax_t MAX_SCANNED_BYTES = std::uintmax_t(64) << 20;

/// The protocols whose assets the walk reads and follows.
constexpr std::array<const char*, 2> WALKED_PROTOCOLS = {CONTENT_PROTOCOL, ENGINE_PROTOCOL};

/// The protocol of an app or engine key ("app:/data/a.png" -> "app"); empty for other keys.
auto get_key_protocol(const std::string& key) -> std::string
{
    for(const auto* protocol : WALKED_PROTOCOLS)
    {
        const std::string prefix = std::string(protocol) + ":/";
        if(key.compare(0, prefix.size(), prefix) == 0)
        {
            return protocol;
        }
    }
    return {};
}

/// The path below its protocol's root of an app or engine key ("app:/data/a.png" -> "data/a.png"); empty for
/// other keys.
auto get_protocol_relative(const std::string& key) -> std::string
{
    const auto protocol = get_key_protocol(key);
    return protocol.empty() ? std::string{} : key.substr(protocol.size() + 2);
}

/// Whether the walk decides if an engine asset ships; the engine's other assets always ship.
auto is_shipped_when_used(const std::string& key) -> bool
{
    return std::any_of(ENGINE_FOLDERS_SHIPPED_WHEN_USED.begin(),
                       ENGINE_FOLDERS_SHIPPED_WHEN_USED.end(),
                       [&key](const char* folder)
                       {
                           return is_key_under(key, folder);
                       });
}

/// Whether every engine asset under `folder` ships whatever the game uses, so a script naming it asks for nothing.
auto is_engine_folder_always_shipped(const std::string& folder) -> bool
{
    return get_key_protocol(folder) == ENGINE_PROTOCOL && !is_shipped_when_used(folder) &&
           std::none_of(ENGINE_FOLDERS_SHIPPED_WHEN_USED.begin(),
                        ENGINE_FOLDERS_SHIPPED_WHEN_USED.end(),
                        [&folder](const char* decided)
                        {
                            return is_key_under(decided, folder);
                        });
}

/// Reads a text file whole; false for a binary, missing or oversized file. The first bytes are read
/// first, so a binary source costs one small read.
auto read_scannable_text_file(const fs::path& file, std::string& text) -> bool
{
    std::ifstream stream(file, std::ios::binary);
    if(!stream)
    {
        return false;
    }
    std::array<char, TEXT_SNIFF_BYTES> head{};
    stream.read(head.data(), std::streamsize(head.size()));
    const auto head_size = std::size_t(stream.gcount());
    if(std::find(head.begin(), head.begin() + std::ptrdiff_t(head_size), '\0') != head.begin() + std::ptrdiff_t(head_size))
    {
        return false;
    }
    fs::error_code ec;
    if(fs::file_size(file, ec) > MAX_SCANNED_BYTES)
    {
        APPLOG_WARNING("Deploy content: {} is too large to read for references. What only it uses must be included "
                       "by a rule.",
                       file.generic_string());
        return false;
    }
    text.assign(head.data(), head_size);
    text.append(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return true;
}

/// A document's text in two parts: the sections of its edit-only components, and the rest.
struct document_parts
{
    std::string kept;
    std::string edit_only;
};

/// The end of the JSON object starting at `open` (a '{') in `text`, past its closing brace; npos when it does not
/// close. Braces inside strings do not count.
auto find_object_end(hpp::string_view text, std::size_t open) -> std::size_t
{
    int depth = 0;
    bool in_string = false;
    for(std::size_t i = open; i < text.size(); ++i)
    {
        const char c = text[i];
        if(in_string)
        {
            if(c == '\\')
            {
                ++i;
            }
            else if(c == '"')
            {
                in_string = false;
            }
            continue;
        }
        if(c == '"')
        {
            in_string = true;
        }
        else if(c == '{')
        {
            ++depth;
        }
        else if(c == '}' && --depth == 0)
        {
            return i + 1;
        }
    }
    return hpp::string_view::npos;
}

/// The range from the '{' past the '}' of the object the quoted key of `name_size` characters at `at` holds; an empty
/// range when it holds no object.
auto find_keyed_object(hpp::string_view text, std::size_t at, std::size_t name_size) -> std::pair<std::size_t, std::size_t>
{
    std::size_t i = at + name_size;
    const auto skip_space = [&]()
    {
        while(i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n'))
        {
            ++i;
        }
    };
    skip_space();
    if(i >= text.size() || text[i] != ':')
    {
        return {0, 0};
    }
    ++i;
    skip_space();
    if(i >= text.size() || text[i] != '{')
    {
        return {0, 0};
    }
    const auto end = find_object_end(text, i);
    if(end == hpp::string_view::npos)
    {
        return {0, 0};
    }
    return {i, end};
}

/// Splits a scene or prefab document's `text` into the sections of the components named `names` and the rest.
auto split_edit_only_sections(hpp::string_view text, const std::vector<std::string>& names) -> document_parts
{
    std::vector<std::pair<std::size_t, std::size_t>> sections;
    for(const auto& name : names)
    {
        const std::string quoted = "\"" + name + "\"";
        for(auto at = text.find(quoted); at != hpp::string_view::npos; at = text.find(quoted, at + quoted.size()))
        {
            const auto section = find_keyed_object(text, at, quoted.size());
            if(section.second > section.first)
            {
                sections.push_back(section);
            }
        }
    }
    document_parts parts;
    if(sections.empty())
    {
        parts.kept.assign(text.data(), text.size());
        return parts;
    }
    std::sort(sections.begin(), sections.end());
    std::size_t kept_from = 0;
    for(const auto& [begin, end] : sections)
    {
        if(begin < kept_from)
        {
            continue;
        }
        parts.kept.append(text.data() + kept_from, begin - kept_from);
        parts.edit_only.append(text.data() + begin, end - begin);
        parts.edit_only.push_back('\n');
        kept_from = end;
    }
    parts.kept.append(text.data() + kept_from, text.size() - kept_from);
    return parts;
}

/// Whether the asset `key` is a scene or prefab document, whose components a deploy cooks.
auto is_component_document(const std::string& key) -> bool
{
    const auto extension = fs::path(key).extension().generic_string();
    return ex::is_format<scene_prefab>(extension) || ex::is_format<prefab>(extension);
}

/// The document names of the terrain modifier components.
auto get_terrain_modifier_names() -> std::vector<std::string>
{
    std::vector<std::string> names;
    hpp::for_each_tuple_type<terrain_modifier_components>(
        [&](auto index)
        {
            using modifier = std::tuple_element_t<decltype(index)::value, terrain_modifier_components>;
            names.push_back(entt::get_name(entt::resolve<modifier>()));
        });
    return names;
}

/// The size of an asset's compiled files under `protocol_root`, the project's or the engine's folder.
auto get_compiled_size(const std::string& key, const fs::path& protocol_root) -> std::uint64_t
{
    std::uint64_t size = 0;
    for(const auto& path : get_compiled_paths(key, protocol_root))
    {
        fs::error_code ec;
        const auto file_size = fs::file_size(path, ec);
        size += ec ? 0 : file_size;
    }
    return size;
}

/// The built-in shapes' folder when `written` starts the key of one in its earlier spelling, which a script
/// completes at run time ("engine:/embedded/icosphere" + level); empty for any other text.
auto get_named_shape_folder(const std::string& written, const content& found) -> std::string
{
    const std::string prefix = EMBEDDED_MESH_PREFIX;
    if(written.compare(0, prefix.size(), prefix) != 0)
    {
        return {};
    }
    const std::string started_key = std::string(BUILT_IN_MESH_FOLDER) + "/" + written.substr(prefix.size());
    const bool starts_a_shape = std::any_of(found.entries.begin(),
                                            found.entries.end(),
                                            [&started_key](const content_entry& entry)
                                            {
                                                return entry.key.compare(0, started_key.size(), started_key) == 0;
                                            });
    return starts_a_shape ? std::string(BUILT_IN_MESH_FOLDER) : std::string{};
}

/// The folder a script path that names no asset points into: before an interpolation ("{"), else its
/// parent folder ("app:/data/levels/level_" + n). A path in the earlier spelling of the built-in shapes points
/// into their folder.
auto get_named_folder(const std::string& path, const content& found) -> std::string
{
    const auto written = path.substr(0, path.find('{'));
    if(const auto shapes = get_named_shape_folder(written, found); !shapes.empty())
    {
        return shapes;
    }
    auto folder = normalize_key(written);
    if(!found.has_folder(folder))
    {
        const size_t slash = folder.rfind('/');
        folder = slash == std::string::npos ? std::string{} : folder.substr(0, slash);
    }
    return found.has_folder(folder) ? folder : std::string{};
}

/// Breadth-first walk over the project's assets from the deploy's roots.
class content_walker
{
public:
    content_walker(const content_source& source, content& result) : source_(source), content_(result)
    {
        index_database();
    }

    void reach_scene(const std::string& key)
    {
        if(!reach(key, content_reason::scene, {}))
        {
            content_.missing_scenes.push_back(key);
        }
    }

    /// The handles the shipped settings hold (splash logos and the like).
    void reach_settings()
    {
        if(!source_.settings_document.empty())
        {
            reach_uids(source_.settings_document, PROJECT_SETTINGS_NAME);
            return;
        }
        std::string text;
        if(read_scannable_text_file(get_file(PROJECT_SETTINGS_KEY), text))
        {
            reach_uids(text, PROJECT_SETTINGS_NAME);
        }
    }

    /// The engine's assets that ship whatever the game uses: those outside the folders the walk decides, and
    /// those the engine loads by path.
    void reach_engine()
    {
        for(std::size_t i = 0; i < content_.entries.size(); ++i)
        {
            const auto& key = content_.entries[i].key;
            if(get_key_protocol(key) == ENGINE_PROTOCOL && !is_shipped_when_used(key))
            {
                reach_index(i, content_reason::engine, {});
            }
        }
        for(const auto* key : ENGINE_LOADED_KEYS)
        {
            reach(key, content_reason::engine, {});
        }
    }

    /// What the project's and the engine's scripts name by path. A path that names no asset is reported as
    /// the folder it points into, since what a script loads from there cannot be followed.
    void reach_script_paths()
    {
        for(const auto& script_key : script_keys_)
        {
            std::string text;
            if(!read_scannable_text_file(get_file(script_key), text))
            {
                continue;
            }
            for(const auto& path : find_quoted_paths(text))
            {
                if(!reach_path(path, content_reason::named_in_script, script_key))
                {
                    add_named_folder(get_named_folder(path, content_), script_key);
                }
            }
        }
    }

    void walk()
    {
        while(!queue_.empty())
        {
            const size_t index = queue_.front();
            queue_.pop_front();
            scan(index);
        }
    }

    /// Records every reference reached from here on into @p references, an asset reached before included.
    void record_references(std::vector<content_reference>& references)
    {
        references_ = &references;
    }

    /// Reads every asset's references, reached or not.
    void scan_all()
    {
        for(std::size_t i = 0; i < content_.entries.size(); ++i)
        {
            scan(i);
        }
        queue_.clear();
    }

    /// From here on, the sections of `components` in the scenes and prefabs scanned are set aside: what they
    /// reference is recorded as edit-only, not followed. Off, every reference is followed (the reference list, a
    /// deploy that ships its documents as they are).
    void set_aside_edit_only(const std::vector<std::string>& components)
    {
        edit_only_components_ = components.empty() ? nullptr : &components;
    }

    /// Whether some scene or prefab holds an edit-only component: one scanned did, or one not scanned does. When none
    /// does, nothing is edit-only and no other asset needs reading for it.
    auto has_edit_only_components() const -> bool
    {
        if(edit_only_components_ == nullptr)
        {
            return false;
        }
        if(!edit_only_referenced_.empty())
        {
            return true;
        }
        for(std::size_t i = 0; i < content_.entries.size(); ++i)
        {
            std::string text;
            const auto& key = content_.entries[i].key;
            if(is_scanned(i) || !is_component_document(key) || !read_scannable_text_file(get_file(key), text))
            {
                continue;
            }
            for(const auto& name : *edit_only_components_)
            {
                if(text.find("\"" + name + "\"") != std::string::npos)
                {
                    return true;
                }
            }
        }
        return false;
    }

    /// Records what the assets the walk did not scan reference, without reaching it: what keeps an asset when
    /// everything ships.
    void collect_unscanned_references()
    {
        for(std::size_t i = 0; i < content_.entries.size(); ++i)
        {
            if(is_scanned(i))
            {
                continue;
            }
            const std::string key = content_.entries[i].key;
            std::string text;
            if(read_scannable_text_file(get_file(key), text))
            {
                set_aside_edit_only_sections(key, text);
                for(const auto& uid : asset_references::find_quoted_uids(text))
                {
                    const auto found = key_by_uid_.find(uid);
                    if(found != key_by_uid_.end())
                    {
                        record_index(content_.find(found->second), referenced_elsewhere_);
                    }
                }
                for(const auto& path : find_quoted_paths(text))
                {
                    record_index(content_.find(path), referenced_elsewhere_);
                }
                if(is_ui_file(key))
                {
                    for(const auto& link : asset_references::find_ui_linked_paths(text))
                    {
                        const auto linked_key = resolve_link(key, link);
                        record_index(linked_key.empty() ? nullptr : content_.find(linked_key), referenced_elsewhere_);
                    }
                }
            }
            const auto uid = uid_by_key_.find(fs::make_path_key(key));
            if(uid != uid_by_key_.end())
            {
                const auto [first, last] = generated_by_source_.equal_range(uid->second);
                for(auto it = first; it != last; ++it)
                {
                    record_index(content_.find(it->second), referenced_elsewhere_);
                }
            }
        }
    }

    /// The project assets the edit-only sections reference and nothing else does: neither what the walk reached nor
    /// what collect_unscanned_references found. An engine asset is never one: the engine decides what of it ships.
    auto get_edit_only() const -> std::vector<std::size_t>
    {
        std::vector<std::size_t> found;
        for(const auto index : edit_only_referenced_)
        {
            const auto& entry = content_.entries[index];
            const bool is_kept = entry.is_used || referenced_elsewhere_.count(index) != 0;
            if(!is_kept && get_key_protocol(entry.key) == CONTENT_PROTOCOL)
            {
                found.push_back(index);
            }
        }
        return found;
    }

private:
    void index_database()
    {
        index_protocol(source_.database, source_.project_root);
        index_protocol(source_.engine_database, source_.engine_root);
        std::sort(content_.entries.begin(),
                  content_.entries.end(),
                  [](const content_entry& lhs, const content_entry& rhs)
                  {
                      return lhs.key < rhs.key;
                  });
        content_.build_index();
        for(size_t i = 0; i < content_.entries.size(); ++i)
        {
            entries_by_stem_.emplace(fs::make_path_key(get_key_without_extension(content_.entries[i].key)), i);
        }
        for(const auto* database : {&source_.database, &source_.engine_database})
        {
            for(const auto& [uid, meta] : *database)
            {
                key_by_uid_.emplace(uid, meta.location);
                uid_by_key_.emplace(fs::make_path_key(meta.location), uid);
            }
        }
        std::sort(script_keys_.begin(), script_keys_.end());
    }

    void index_protocol(const asset_database::database_t& database, const fs::path& root)
    {
        for(const auto& [uid, meta] : database)
        {
            if(is_asset_key<script>(meta.location))
            {
                script_keys_.push_back(meta.location);
                continue;
            }
            if(get_compiled_paths(meta.location, root).empty())
            {
                continue;
            }
            content_.entries.push_back({meta.location, false, content_reason::unused, {}, get_compiled_size(meta.location, root)});
            if(meta.meta.generated.is_generated())
            {
                generated_by_source_.emplace(meta.meta.generated.source_uid, meta.location);
            }
        }
    }

    auto get_file(const std::string& key) const -> fs::path
    {
        const auto& root = get_key_protocol(key) == ENGINE_PROTOCOL ? source_.engine_root : source_.project_root;
        return root / get_protocol_relative(key);
    }

    /// The quoted app:/ and engine:/ paths in a text.
    static auto find_quoted_paths(hpp::string_view text) -> std::vector<std::string>
    {
        std::vector<std::string> paths;
        for(const auto* protocol : WALKED_PROTOCOLS)
        {
            auto found = asset_references::find_quoted_protocol_paths(text, protocol);
            paths.insert(paths.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
        }
        return paths;
    }

    /// Marks the asset used and queues it. False when the key names no asset that can ship.
    auto reach(const std::string& key, content_reason use, const std::string& used_by) -> bool
    {
        const auto* entry = content_.find(key);
        if(entry == nullptr)
        {
            return false;
        }
        reach_index(std::size_t(entry - content_.entries.data()), use, used_by);
        return true;
    }

    void reach_index(std::size_t index, content_reason use, const std::string& used_by)
    {
        auto& entry = content_.entries[index];
        if(references_ != nullptr && !used_by.empty() && used_by != entry.key)
        {
            references_->push_back({used_by, entry.key});
        }
        if(entry.is_used)
        {
            return;
        }
        entry.is_used = true;
        entry.use = use;
        entry.used_by = used_by;
        queue_.push_back(index);
    }

    /// An asset path as written: an exact key, else a key without its extension, as the asset manager
    /// resolves one. False when it names no asset.
    auto reach_path(const std::string& path, content_reason use, const std::string& used_by) -> bool
    {
        if(reach(path, use, used_by))
        {
            return true;
        }
        // A built-in shape or a default material named the way it was spelled before it was a file still loads that
        // file.
        if(const auto engine_key = get_engine_key_of_embedded(path); !engine_key.empty())
        {
            return reach(engine_key, use, used_by);
        }
        const auto [first, last] = entries_by_stem_.equal_range(fs::make_path_key(path));
        for(auto it = first; it != last; ++it)
        {
            reach_index(it->second, use, used_by);
        }
        return first != last;
    }

    void reach_uids(hpp::string_view text, const std::string& used_by)
    {
        for(const auto& uid : asset_references::find_quoted_uids(text))
        {
            const auto found = key_by_uid_.find(uid);
            if(found != key_by_uid_.end())
            {
                reach(found->second, content_reason::referenced, used_by);
            }
        }
    }

    void add_named_folder(const std::string& folder, const std::string& script_key)
    {
        if(folder.empty() || is_same_key(folder, ex::get_data_directory(get_key_protocol(folder))) ||
           is_engine_folder_always_shipped(folder))
        {
            return;
        }
        auto listed = std::find_if(content_.named_folders.begin(),
                                   content_.named_folders.end(),
                                   [&folder](const named_folder& candidate)
                                   {
                                       return is_same_key(candidate.key, folder);
                                   });
        if(listed == content_.named_folders.end())
        {
            content_.named_folders.push_back({folder, {}});
            listed = std::prev(content_.named_folders.end());
        }
        auto& scripts = listed->scripts;
        if(std::find(scripts.begin(), scripts.end(), script_key) == scripts.end())
        {
            scripts.push_back(script_key);
        }
    }

    /// The references of one reached asset: uids and asset paths in its text, the files a UI document
    /// or style sheet links, and the assets its import writes beside it.
    void scan(std::size_t index)
    {
        if(scanned_.size() != content_.entries.size())
        {
            scanned_.assign(content_.entries.size(), false);
        }
        scanned_[index] = true;
        const std::string key = content_.entries[index].key;
        std::string text;
        if(read_scannable_text_file(get_file(key), text))
        {
            set_aside_edit_only_sections(key, text);
            reach_uids(text, key);
            for(const auto& path : find_quoted_paths(text))
            {
                reach_path(path, content_reason::referenced, key);
            }
            if(is_ui_file(key))
            {
                reach_ui_links(key, text);
            }
        }
        const auto uid = uid_by_key_.find(fs::make_path_key(key));
        if(uid == uid_by_key_.end())
        {
            return;
        }
        const auto [first, last] = generated_by_source_.equal_range(uid->second);
        for(auto it = first; it != last; ++it)
        {
            reach(it->second, content_reason::referenced, key);
        }
    }

    /// Takes the edit-only components' sections out of a scene or prefab's `text`: what they reference is recorded,
    /// not followed.
    void set_aside_edit_only_sections(const std::string& key, std::string& text)
    {
        if(edit_only_components_ == nullptr || !is_component_document(key))
        {
            return;
        }
        auto parts = split_edit_only_sections(text, *edit_only_components_);
        if(parts.edit_only.empty())
        {
            return;
        }
        for(const auto& uid : asset_references::find_quoted_uids(parts.edit_only))
        {
            const auto found = key_by_uid_.find(uid);
            if(found != key_by_uid_.end())
            {
                record_index(content_.find(found->second), edit_only_referenced_);
            }
        }
        for(const auto& path : find_quoted_paths(parts.edit_only))
        {
            record_index(content_.find(path), edit_only_referenced_);
        }
        text = std::move(parts.kept);
    }

    /// Adds @p entry's index to @p indices; nothing for null.
    void record_index(const content_entry* entry, std::set<std::size_t>& indices) const
    {
        if(entry != nullptr)
        {
            indices.insert(std::size_t(entry - content_.entries.data()));
        }
    }

    auto is_scanned(std::size_t index) const -> bool
    {
        return index < scanned_.size() && scanned_[index];
    }

    static auto is_ui_file(const std::string& key) -> bool
    {
        const auto extension = fs::path(key).extension().generic_string();
        return ex::is_format<ui_tree>(extension) || ex::is_format<style_sheet>(extension);
    }

    /// A link relative to the document's folder, or a protocol path, as a key; empty when it leaves the
    /// document's protocol.
    static auto resolve_link(const std::string& from_key, const std::string& link) -> std::string
    {
        if(link.find(":/") != std::string::npos)
        {
            return link;
        }
        const auto relative = (fs::path(get_protocol_relative(from_key)).parent_path() / link).lexically_normal().generic_string();
        const bool leaves_protocol = relative.empty() || relative.compare(0, 2, "..") == 0;
        return leaves_protocol ? std::string{} : get_key_protocol(from_key) + ":/" + relative;
    }

    void reach_ui_links(const std::string& key, const std::string& text)
    {
        for(const auto& link : asset_references::find_ui_linked_paths(text))
        {
            const auto linked_key = resolve_link(key, link);
            if(!linked_key.empty())
            {
                reach_path(linked_key, content_reason::referenced, key);
            }
        }
    }

    const content_source& source_;
    content& content_;
    std::unordered_multimap<std::string, std::size_t> entries_by_stem_;
    std::map<hpp::uuid, std::string> key_by_uid_;
    std::unordered_map<std::string, hpp::uuid> uid_by_key_;
    std::multimap<hpp::uuid, std::string> generated_by_source_;
    std::vector<std::string> script_keys_;
    std::deque<std::size_t> queue_;
    std::vector<content_reference>* references_{};
    /// The components whose sections are set aside; null while none are.
    const std::vector<std::string>* edit_only_components_{};
    /// The assets the edit-only sections of the documents scanned reference.
    std::set<std::size_t> edit_only_referenced_;
    /// The assets the documents the walk did not scan reference outside their edit-only sections.
    std::set<std::size_t> referenced_elsewhere_;
    /// Per entry, whether it was scanned.
    std::vector<bool> scanned_;
};

/**
 * @brief Marks content_reason::edit_only what only edit-only components reference, after `walker` walked `result`.
 * When everything ships (`everything_ships`), what the assets the walk did not reach reference keeps an asset too, so
 * they are read as well, once some scene or prefab holds an edit-only component.
 */
void mark_edit_only(content_walker& walker, content& result, bool everything_ships)
{
    if(!walker.has_edit_only_components())
    {
        return;
    }
    if(everything_ships)
    {
        walker.collect_unscanned_references();
    }
    for(const auto index : walker.get_edit_only())
    {
        auto& entry = result.entries[index];
        entry.use = content_reason::edit_only;
        entry.used_by.clear();
    }
}

/// The length of the longest rule in `rules` that covers `key`; 0 when none does.
auto find_closest_rule_length(const std::vector<std::string>& rules, const std::string& key) -> std::size_t
{
    std::size_t length = 0;
    for(const auto& rule : rules)
    {
        if(is_key_under(key, rule))
        {
            length = std::max(length, normalize_key(rule).size());
        }
    }
    return length;
}

void erase_rules_under(std::vector<std::string>& rules, const std::string& key)
{
    rules.erase(std::remove_if(rules.begin(),
                               rules.end(),
                               [&key](const std::string& rule)
                               {
                                   return is_key_under(rule, key);
                               }),
                rules.end());
}

/// Whether every asset at or under `key` ships as `is_wanted` says.
auto is_everything_under(const deploy_settings& params, const content& content, const std::string& key, bool is_wanted)
    -> bool
{
    return std::all_of(content.entries.begin(),
                       content.entries.end(),
                       [&](const content_entry& entry)
                       {
                           return !is_key_under(entry.key, key) || is_shipped(params, entry) == is_wanted;
                       });
}

/// The key as the project spells it: an entry's key, or the matching start of one under it.
auto spell_like_project(const std::string& key, const content& content) -> std::string
{
    if(const auto* entry = content.find(key))
    {
        return entry->key;
    }
    const auto found = std::find_if(content.entries.begin(),
                                    content.entries.end(),
                                    [&key](const content_entry& entry)
                                    {
                                        return is_key_under(entry.key, key);
                                    });
    return found == content.entries.end() ? key : found->key.substr(0, key.size());
}

/// Normalizes, respells and dedupes one key list; appends the keys that name nothing to `unknown`.
void normalize_key_list(std::vector<std::string>& keys, const content& content, std::vector<std::string>& unknown)
{
    std::vector<std::string> normalized;
    std::unordered_set<std::string> seen;
    for(const auto& key : keys)
    {
        const auto normal = normalize_key(key);
        if(!content.find(normal) && !content.has_folder(normal))
        {
            unknown.push_back(normal);
        }
        if(seen.insert(fs::make_path_key(normal)).second)
        {
            normalized.push_back(spell_like_project(normal, content));
        }
    }
    keys = std::move(normalized);
}

auto has_key(const std::vector<std::string>& keys, const std::string& key) -> bool
{
    return std::any_of(keys.begin(),
                       keys.end(),
                       [&key](const std::string& listed)
                       {
                           return is_same_key(listed, key);
                       });
}

auto make_content(const content_source& source) -> content
{
    content result;
    content_walker walker(source, result);
    return result;
}
} // namespace

auto content::find(const std::string& key) const -> const content_entry*
{
    const auto found = index_.find(fs::make_path_key(normalize_key(key)));
    return found == index_.end() ? nullptr : &entries[found->second];
}

auto content::has_folder(const std::string& key) const -> bool
{
    const auto folder = normalize_key(key);
    return !folder.empty() && std::any_of(entries.begin(),
                                          entries.end(),
                                          [&folder](const content_entry& entry)
                                          {
                                              return is_key_under(entry.key, folder) && !is_same_key(entry.key, folder);
                                          });
}

void content::build_index()
{
    index_.clear();
    for(std::size_t i = 0; i < entries.size(); ++i)
    {
        index_.emplace(fs::make_path_key(entries[i].key), i);
    }
}

auto make_project_content_source(asset_manager& am, const settings& shipped_settings) -> content_source
{
    const std::string root = std::string(CONTENT_PROTOCOL) + ":/";
    const std::string engine_root = std::string(ENGINE_PROTOCOL) + ":/";
    return {am.get_database_snapshot(root),
            fs::resolve_protocol(root),
            serialization::save_to_document(shipped_settings, SETTINGS_DOCUMENT_ROOT),
            am.get_database_snapshot(engine_root),
            fs::resolve_protocol(engine_root),
            get_terrain_modifier_names()};
}

auto detect_content(const content_source& source, const deploy_settings& params, const std::string& startup_scene)
    -> content
{
    content result;
    content_walker walker(source, result);
    // A cooked deploy strips the edit-only components from the documents it ships; an uncooked one ships them as they
    // are, with everything they reference.
    if(params.deploy_cooked_assets)
    {
        walker.set_aside_edit_only(source.edit_only_components);
    }
    if(!startup_scene.empty())
    {
        walker.reach_scene(startup_scene);
    }
    for(const auto& scene : params.deploy_scenes)
    {
        walker.reach_scene(scene);
    }
    walker.reach_settings();
    walker.reach_engine();
    walker.reach_script_paths();
    walker.walk();
    mark_edit_only(walker, result, !params.deploy_only_used_assets);
    return result;
}

auto list_content(const content_source& source) -> content
{
    return make_content(source);
}

auto list_content(const content_source& source, const deploy_settings& params) -> content
{
    content result;
    content_walker walker(source, result);
    if(!params.deploy_cooked_assets)
    {
        return result;
    }
    walker.set_aside_edit_only(source.edit_only_components);
    if(!walker.has_edit_only_components())
    {
        return result;
    }
    // What the settings and scripts name keeps an asset as much as what any asset references; the listing itself
    // reports no use.
    walker.reach_settings();
    walker.reach_script_paths();
    walker.collect_unscanned_references();
    const auto edit_only = walker.get_edit_only();
    for(auto& entry : result.entries)
    {
        entry.is_used = false;
        entry.use = content_reason::unused;
        entry.used_by.clear();
    }
    for(const auto index : edit_only)
    {
        result.entries[index].use = content_reason::edit_only;
    }
    return result;
}

auto find_content_references(const content_source& source) -> std::vector<content_reference>
{
    content result;
    std::vector<content_reference> references;
    content_walker walker(source, result);
    walker.record_references(references);
    walker.reach_settings();
    walker.reach_script_paths();
    walker.scan_all();
    std::sort(references.begin(),
              references.end(),
              [](const content_reference& lhs, const content_reference& rhs)
              {
                  return std::tie(lhs.from, lhs.to) < std::tie(rhs.from, rhs.to);
              });
    references.erase(std::unique(references.begin(),
                                 references.end(),
                                 [](const content_reference& lhs, const content_reference& rhs)
                                 {
                                     return lhs.from == rhs.from && lhs.to == rhs.to;
                                 }),
                     references.end());
    return references;
}

auto find_rule(const deploy_settings& params, const std::string& key) -> content_rule
{
    const std::size_t include_length = find_closest_rule_length(params.deploy_included, key);
    const std::size_t exclude_length = find_closest_rule_length(params.deploy_excluded, key);
    if(include_length == 0 && exclude_length == 0)
    {
        return content_rule::none;
    }
    return include_length > exclude_length ? content_rule::include : content_rule::exclude;
}

auto has_own_rule(const deploy_settings& params, const std::string& key) -> bool
{
    return has_key(params.deploy_included, key) || has_key(params.deploy_excluded, key);
}

auto is_shipped(const deploy_settings& params, const content_entry& entry) -> bool
{
    switch(find_rule(params, entry.key))
    {
        case content_rule::include:
            return true;
        case content_rule::exclude:
            return false;
        case content_rule::none:
        default:
            return entry.use != content_reason::edit_only && (!params.deploy_only_used_assets || entry.is_used);
    }
}

auto get_reason(const deploy_settings& params, const content_entry& entry) -> content_reason
{
    switch(find_rule(params, entry.key))
    {
        case content_rule::include:
            return content_reason::included;
        case content_rule::exclude:
            return content_reason::excluded;
        case content_rule::none:
        default:
            return entry.use;
    }
}

auto passes_filter(const deploy_settings& params, const content_entry& entry, content_filter filter) -> bool
{
    switch(filter)
    {
        case content_filter::shipped:
            return is_shipped(params, entry);
        case content_filter::left_out:
            return !is_shipped(params, entry);
        case content_filter::changed:
            return find_rule(params, entry.key) != content_rule::none;
        case content_filter::all:
        default:
            return true;
    }
}

void set_shipped(deploy_settings& params, const content& content, const std::string& key, bool is_wanted)
{
    reset_rules(params, key);
    if(!is_everything_under(params, content, key, is_wanted))
    {
        (is_wanted ? params.deploy_included : params.deploy_excluded).push_back(spell_like_project(normalize_key(key), content));
    }
}

void reset_rules(deploy_settings& params, const std::string& key)
{
    erase_rules_under(params.deploy_included, key);
    erase_rules_under(params.deploy_excluded, key);
}

auto is_filtered(const deploy_settings& params) -> bool
{
    return params.deploy_only_used_assets || !params.deploy_excluded.empty();
}

auto needs_walk(const deploy_settings& params) -> bool
{
    return params.deploy_only_used_assets;
}

auto get_left_out_keys(const deploy_settings& params, const content& content) -> left_out_assets
{
    left_out_assets left_out;
    for(const auto& entry : content.entries)
    {
        if(!is_shipped(params, entry))
        {
            left_out.insert(entry.key);
        }
    }
    return left_out;
}

auto find_orphan_rules(const deploy_settings& params, const content& content) -> std::vector<std::string>
{
    std::vector<std::string> orphans;
    for(const auto* rules : {&params.deploy_included, &params.deploy_excluded})
    {
        std::copy_if(rules->begin(),
                     rules->end(),
                     std::back_inserter(orphans),
                     [&content](const std::string& rule)
                     {
                         return content.find(rule) == nullptr && !content.has_folder(rule);
                     });
    }
    return orphans;
}

auto normalize_keys(deploy_settings& params, const content& content) -> std::vector<std::string>
{
    std::vector<std::string> unknown;
    normalize_key_list(params.deploy_scenes, content, unknown);
    normalize_key_list(params.deploy_included, content, unknown);
    normalize_key_list(params.deploy_excluded, content, unknown);
    return unknown;
}

auto get_reason_name(content_reason reason) -> const char*
{
    switch(reason)
    {
        case content_reason::scene:
            return "scene";
        case content_reason::referenced:
            return "referenced";
        case content_reason::named_in_script:
            return "named_in_script";
        case content_reason::engine:
            return "engine";
        case content_reason::included:
            return "included";
        case content_reason::excluded:
            return "excluded";
        case content_reason::edit_only:
            return "edit_only";
        case content_reason::unused:
        default:
            return "unused";
    }
}

auto get_filter_name(content_filter filter) -> const char*
{
    switch(filter)
    {
        case content_filter::shipped:
            return "shipped";
        case content_filter::left_out:
            return "left_out";
        case content_filter::changed:
            return "changed";
        case content_filter::all:
        default:
            return "all";
    }
}

auto parse_filter(const std::string& name, content_filter& filter) -> bool
{
    constexpr std::array<content_filter, 4> filters = {content_filter::all,
                                                        content_filter::shipped,
                                                        content_filter::left_out,
                                                        content_filter::changed};
    const auto found = std::find_if(filters.begin(),
                                    filters.end(),
                                    [&name](content_filter candidate)
                                    {
                                        return name == get_filter_name(candidate);
                                    });
    if(found == filters.end())
    {
        return false;
    }
    filter = *found;
    return true;
}

} // namespace unravel::deployment
