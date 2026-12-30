#include "package_export.h"
#include "package_archive.h"
#include "package_version.h"

#include <deploy/folders.h>
#include <deploy/keys.h>
#include <engine/meta/ecs/components/script_component.hpp>
#include <engine/meta/ecs/entity.hpp>
#include <version/version.h>

#include <algorithm>
#include <deque>
#include <fstream>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace unravel::packages
{
namespace
{
constexpr const char* EXPORT_DATA_PREFIX = "app:/data/";
constexpr const char* EXPORT_ENGINE_ROOT = "engine:/";
constexpr const char* EXPORT_SCENE_TYPE = ".spfb";
constexpr const char* EXPORT_PREFAB_TYPE = ".pfb";
constexpr const char* EXPORT_TYPE_KEY = "\"type\"";
/// The documents a package carries beside its content when its folder has them.
constexpr const char* EXPORT_DOCUMENTS[] = {PACKAGE_README_NAME, PACKAGE_LICENSE_NAME, PACKAGE_CHANGELOG_NAME};

auto is_document_type(const std::string& type) -> bool
{
    return type == EXPORT_SCENE_TYPE || type == EXPORT_PREFAB_TYPE;
}

auto read_bytes(const fs::path& file, fs::byte_array_t& bytes) -> bool
{
    std::ifstream stream(file, std::ios::binary);
    if(!stream.good())
    {
        return false;
    }
    bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return true;
}

auto skip_space(const std::string& text, std::size_t position) -> std::size_t
{
    while(position < text.size() && (text[position] == ' ' || text[position] == '\n' || text[position] == '\r' || text[position] == '\t'))
    {
        ++position;
    }
    return position;
}

/// The quoted string at `position`; npos in `end` when there is none.
auto read_quoted(const std::string& text, std::size_t position, std::size_t& end) -> std::string
{
    end = std::string::npos;
    if(position >= text.size() || text[position] != '"')
    {
        return {};
    }
    const auto close = text.find('"', position + 1);
    if(close == std::string::npos)
    {
        return {};
    }
    end = close + 1;
    return text.substr(position + 1, close - position - 1);
}

/// The script types a scene or prefab document holds: a "type" directly followed by the script's "@slot".
auto find_script_type_names(const std::string& text) -> std::vector<std::string>
{
    std::vector<std::string> names;
    const std::string slot_key = std::string("\"") + SCRIPT_SLOT_KEY + "\"";
    std::size_t position = text.find(EXPORT_TYPE_KEY);
    while(position != std::string::npos)
    {
        std::size_t cursor = skip_space(text, position + std::char_traits<char>::length(EXPORT_TYPE_KEY));
        if(cursor < text.size() && text[cursor] == ':')
        {
            std::size_t end = 0;
            const auto value = read_quoted(text, skip_space(text, cursor + 1), end);
            if(end != std::string::npos)
            {
                cursor = skip_space(text, end);
                if(cursor < text.size() && text[cursor] == ',')
                {
                    cursor = skip_space(text, cursor + 1);
                    if(text.compare(cursor, slot_key.size(), slot_key) == 0 && !value.empty() &&
                       std::find(names.begin(), names.end(), value) == names.end())
                    {
                        names.push_back(value);
                    }
                }
            }
        }
        position = text.find(EXPORT_TYPE_KEY, position + 1);
    }
    return names;
}

/// Walks the references from the folder's files and adds what they reach.
class export_walker
{
public:
    export_walker(const export_source& source, export_plan& plan) : source_(source), plan_(plan)
    {
        for(const auto& [uid, meta] : source.content.database)
        {
            app_by_key_.emplace(fs::make_path_key(meta.location), std::make_pair(uid, &meta));
        }
        for(const auto& [uid, meta] : source.content.engine_database)
        {
            engine_by_key_.emplace(fs::make_path_key(meta.location), uid);
        }
        for(const auto& reference : deployment::find_content_references(source.content))
        {
            references_[fs::make_path_key(reference.from)].push_back(reference.to);
        }
    }

    void add_folder()
    {
        for(const auto& [uid, meta] : source_.content.database)
        {
            if(deployment::is_key_under(meta.location, plan_.folder_key))
            {
                add(meta.location, export_reason::in_folder, {});
            }
        }
    }

    void walk()
    {
        while(!queue_.empty())
        {
            const auto key = queue_.front();
            queue_.pop_front();
            follow_references(key);
            follow_script_types(key);
        }
    }

private:
    void add(const std::string& key, export_reason reason, const std::string& used_by)
    {
        const auto found = app_by_key_.find(fs::make_path_key(key));
        if(found == app_by_key_.end() || !seen_.insert(found->second.first).second)
        {
            return;
        }
        const auto& [uid, meta] = found->second;
        if(const auto* provider = is_code_key(key) ? find_code_provider(plan_, meta->location, uid) : nullptr)
        {
            add_dependency(*provider, plan_);
            return;
        }
        auto entry = make_export_entry(plan_, meta->location, uid, reason, used_by);
        if(entry.path.empty())
        {
            return;
        }
        plan_.entries.push_back(std::move(entry));
        queue_.push_back(meta->location);
    }

    void follow_references(const std::string& key)
    {
        const auto found = references_.find(fs::make_path_key(key));
        if(found == references_.end())
        {
            return;
        }
        for(const auto& target : found->second)
        {
            if(deployment::is_key_under(target, EXPORT_ENGINE_ROOT))
            {
                add_engine_asset(target);
                continue;
            }
            add(target, export_reason::referenced, key);
        }
    }

    void follow_script_types(const std::string& key)
    {
        std::string text;
        if(!is_document_type(fs::path(key).extension().string()) ||
           !deployment::read_whole_file(get_source_path(plan_.project_root, key), text))
        {
            return;
        }
        for(const auto& name : find_script_type_names(text))
        {
            const auto scripts = plan_.scripts->find_declaring(name);
            for(const auto* script : scripts)
            {
                add(script->key, export_reason::script, key);
            }
            auto& unresolved = plan_.unresolved_script_types;
            if(scripts.empty() && source_.engine_components.count(name) == 0 &&
               std::find(unresolved.begin(), unresolved.end(), name) == unresolved.end())
            {
                unresolved.push_back(name);
            }
        }
    }

    void add_engine_asset(const std::string& key)
    {
        const auto found = engine_by_key_.find(fs::make_path_key(key));
        if(found == engine_by_key_.end() || !engine_seen_.insert(found->second).second)
        {
            return;
        }
        plan_.engine_assets.push_back({found->second, key});
    }

    const export_source& source_;
    export_plan& plan_;
    std::unordered_map<std::string, std::pair<hpp::uuid, const asset_database::meta*>> app_by_key_;
    std::unordered_map<std::string, hpp::uuid> engine_by_key_;
    std::unordered_map<std::string, std::vector<std::string>> references_;
    std::unordered_set<hpp::uuid> seen_;
    std::unordered_set<hpp::uuid> engine_seen_;
    std::deque<std::string> queue_;
};

/// The defaults of a folder without a package.json: a name and a title made from the folder's name.
auto make_default_definition(const std::string& root) -> package_manifest
{
    package_manifest definition;
    const auto folder_name = fs::path(root).filename().string();
    definition.display_name = folder_name;
    std::string name;
    for(const char value : folder_name)
    {
        const auto c = static_cast<unsigned char>(value);
        if(std::isalnum(c) != 0)
        {
            name.push_back(char(std::tolower(c)));
        }
        else if(!name.empty() && name.back() != '-')
        {
            name.push_back('-');
        }
    }
    while(!name.empty() && name.back() == '-')
    {
        name.pop_back();
    }
    definition.name = "com.project." + (name.empty() ? std::string("package") : name);
    definition.version = "1.0.0";
    return definition;
}

/// The manifest's record of one file; false with `err` set when the file or its .meta cannot be read.
auto make_package_file(const fs::path& project_root, const export_entry& entry, package_file& file, std::string& err) -> bool
{
    const auto source = get_source_path(project_root, entry.key);
    fs::byte_array_t bytes;
    fs::byte_array_t meta_bytes;
    if(!read_bytes(source, bytes))
    {
        err = "Could not read " + entry.key + ".";
        return false;
    }
    if(!read_bytes(fs::path(source.string() + ".meta"), meta_bytes))
    {
        err = entry.key + " has no .meta file. Let the editor finish importing it, then export again.";
        return false;
    }
    file.path = entry.path;
    file.uid = entry.uid;
    file.type = entry.type;
    file.size = bytes.size();
    file.hash = fingerprint_bytes(bytes);
    file.meta_hash = fingerprint_bytes(meta_bytes);
    const hpp::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if(is_document_type(entry.type))
    {
        file.document_version = read_document_version(text);
    }
    return true;
}

/// The dependencies `declared` with the ones the plan found: a declared range that takes the version used stays.
auto merge_dependencies(const std::vector<package_dependency>& declared, const export_plan& plan)
    -> std::vector<package_dependency>
{
    auto merged = declared;
    for(const auto& found : plan.dependencies)
    {
        const auto known = std::find_if(merged.begin(),
                                        merged.end(),
                                        [&found](const package_dependency& dependency)
                                        {
                                            return dependency.name == found.name;
                                        });
        if(known == merged.end())
        {
            merged.push_back(found);
        }
        else if(!known->range.empty() && !is_in_range(plan.packages->find(found.name)->version, known->range))
        {
            known->range = found.range;
        }
    }
    return merged;
}
} // namespace

auto export_plan::get_included_count() const -> std::size_t
{
    return std::size_t(std::count_if(entries.begin(),
                                     entries.end(),
                                     [](const export_entry& entry)
                                     {
                                         return entry.is_included;
                                     }));
}

auto export_plan::get_included_size() const -> std::uint64_t
{
    std::uint64_t size = 0;
    for(const auto& entry : entries)
    {
        size += entry.is_included ? entry.size : 0;
    }
    return size;
}

auto export_plan::get_included_script_count() const -> std::size_t
{
    return std::size_t(std::count_if(entries.begin(),
                                     entries.end(),
                                     [](const export_entry& entry)
                                     {
                                         return entry.is_included && is_script_key(entry.key);
                                     }));
}

auto export_plan::has_included_code() const -> bool
{
    return std::any_of(entries.begin(),
                       entries.end(),
                       [](const export_entry& entry)
                       {
                           return entry.is_included && is_code_key(entry.key);
                       });
}

auto make_export_entry(const export_plan& plan,
                       const std::string& key,
                       const hpp::uuid& uid,
                       export_reason reason,
                       const std::string& used_by) -> export_entry
{
    export_entry entry;
    entry.key = key;
    entry.path = get_data_path(key);
    entry.uid = uid;
    entry.type = fs::path(key).extension().string();
    entry.reason = reason;
    entry.used_by = used_by;
    entry.is_outside_root = !deployment::is_key_under(key, plan.folder_key);
    fs::error_code ec;
    entry.size = fs::file_size(get_source_path(plan.project_root, key), ec);
    return entry;
}

auto find_code_provider(const export_plan& plan, const std::string& key, const hpp::uuid& uid) -> const project_package*
{
    if(deployment::is_key_under(key, plan.folder_key))
    {
        return nullptr;
    }
    const auto* owner = plan.packages->find_owner(key, uid);
    return owner != nullptr && owner->name != plan.definition.name ? owner : nullptr;
}

auto add_dependency(const project_package& package, export_plan& plan) -> bool
{
    if(find_dependency(plan.dependencies, package.name) != nullptr)
    {
        return false;
    }
    plan.dependencies.push_back({package.name, parse_version(package.version) ? "^" + package.version : std::string{}});
    return true;
}

auto get_definition_path(const fs::path& project_root, const std::string& root) -> fs::path
{
    return project_root / "data" / fs::path(root) / PACKAGE_MANIFEST_NAME;
}

auto get_data_path(const std::string& key) -> std::string
{
    const std::string prefix = EXPORT_DATA_PREFIX;
    const bool is_data_key =
        key.size() >= prefix.size() && fs::make_path_key(key.substr(0, prefix.size())) == fs::make_path_key(prefix);
    return is_data_key ? key.substr(prefix.size()) : std::string{};
}

auto get_data_key(const std::string& path) -> std::string
{
    return std::string(EXPORT_DATA_PREFIX) + path;
}

auto get_export_reason_name(export_reason reason) -> const char*
{
    switch(reason)
    {
        case export_reason::in_folder:
            return "In the folder";
        case export_reason::referenced:
            return "Referenced";
        case export_reason::script:
            return "Script in use";
        case export_reason::library:
            return "Library in use";
    }
    return "";
}

auto plan_export(const export_source& source, const std::string& folder_key) -> export_plan
{
    export_plan plan;
    plan.folder_key = folder_key;
    while(!plan.folder_key.empty() && plan.folder_key.back() == '/')
    {
        plan.folder_key.pop_back();
    }
    plan.root = get_data_path(plan.folder_key);
    plan.project_root = source.content.project_root;
    const auto definition_path = get_definition_path(plan.project_root, plan.root);
    std::string err;
    fs::error_code ec;
    plan.has_definition = fs::exists(definition_path, ec) && load_manifest(definition_path, plan.definition, err);
    if(!plan.has_definition)
    {
        plan.definition = make_default_definition(plan.root);
    }
    plan.definition.root = plan.root;
    package_registry registry;
    load_registry(get_registry_path(plan.project_root), registry, err);
    const auto& database = source.content.database;
    plan.packages = std::make_shared<const project_packages>(plan.project_root, registry, database);
    plan.scripts = std::make_shared<const project_scripts>(plan.project_root, database, *plan.packages);
    export_walker walker(source, plan);
    walker.add_folder();
    walker.walk();
    std::sort(plan.entries.begin(),
              plan.entries.end(),
              [](const export_entry& lhs, const export_entry& rhs)
              {
                  return lhs.path < rhs.path;
              });
    std::sort(plan.engine_assets.begin(),
              plan.engine_assets.end(),
              [](const package_engine_asset& lhs, const package_engine_asset& rhs)
              {
                  return lhs.key < rhs.key;
              });
    return plan;
}

auto export_package(const export_plan& plan,
                    const package_manifest& definition,
                    const fs::path& output_file,
                    std::string& err,
                    package_manifest* written) -> bool
{
    package_manifest manifest = definition;
    manifest.format_version = PACKAGE_FORMAT_VERSION;
    manifest.root = plan.root;
    manifest.exported_with = version::get_current().to_string();
    manifest.engine_assets = plan.engine_assets;
    manifest.dependencies = merge_dependencies(definition.dependencies, plan);
    manifest.files.clear();
    if(const auto name_problem = check_package_name(manifest.name); !name_problem.empty())
    {
        err = name_problem;
        return false;
    }
    std::vector<package_input> inputs;
    for(const auto& entry : plan.entries)
    {
        if(!entry.is_included)
        {
            continue;
        }
        package_file file;
        if(!make_package_file(plan.project_root, entry, file, err))
        {
            return false;
        }
        const auto source = get_source_path(plan.project_root, entry.key);
        inputs.push_back({entry.path, source, fs::path(source.string() + ".meta")});
        manifest.files.push_back(std::move(file));
    }
    if(manifest.files.empty())
    {
        err = "The package would hold no file.";
        return false;
    }
    if(!manifest.entry_scene.empty() && manifest.find_file(manifest.entry_scene) == nullptr)
    {
        manifest.entry_scene.clear();
    }
    std::vector<std::pair<std::string, fs::path>> documents;
    fs::error_code ec;
    for(const auto* name : EXPORT_DOCUMENTS)
    {
        const auto document = plan.project_root / "data" / fs::path(plan.root) / name;
        if(fs::exists(document, ec))
        {
            documents.emplace_back(name, document);
        }
    }
    if(!write_package(output_file, manifest, inputs, documents, err))
    {
        return false;
    }
    if(written != nullptr)
    {
        *written = std::move(manifest);
    }
    return true;
}

} // namespace unravel::packages
