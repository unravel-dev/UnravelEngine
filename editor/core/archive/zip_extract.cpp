#include "zip_extract.h"
#include "zip_miniz.h"

#include <filesystem/portable_path.h>
#include <filesystem/shared_file.h>

#include <fstream>
#include <vector>

namespace unravel::archive
{
namespace
{

/// The system that made an entry, in the high byte of its "version made by": its external attributes then hold the
/// file mode in their high half.
constexpr int ZIP_MADE_BY_SHIFT = 8;
constexpr int ZIP_MADE_BY_UNIX = 3;
constexpr int ZIP_FILE_MODE_SHIFT = 16;
constexpr std::uint32_t ZIP_FILE_TYPE_MASK = 0170000;
constexpr std::uint32_t ZIP_FILE_TYPE_LINK = 0120000;

/// A file or a folder to make.
struct zip_entry
{
    mz_uint index = 0;
    /// Relative to the folder the archive is extracted to.
    fs::path path;
    std::uint64_t size = 0;
    bool is_folder = false;
};

/// An archive open for reading.
class zip_reader
{
public:
    explicit zip_reader(const fs::path& path)
    {
        if(!file_.open(path))
        {
            return;
        }
        mz_zip_zero_struct(&archive_);
        archive_.m_pRead = read;
        archive_.m_pIO_opaque = this;
        is_open_ = mz_zip_reader_init(&archive_, file_.size(), MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY) == MZ_TRUE;
    }

    ~zip_reader()
    {
        if(is_open_)
        {
            mz_zip_reader_end(&archive_);
        }
    }

    zip_reader(const zip_reader&) = delete;
    auto operator=(const zip_reader&) -> zip_reader& = delete;

    /// False when the file cannot be read or is no ZIP archive.
    auto is_open() const -> bool
    {
        return is_open_;
    }

    auto get() -> mz_zip_archive&
    {
        return archive_;
    }

private:
    static auto read(void* opaque, mz_uint64 offset, void* buffer, std::size_t size) -> std::size_t
    {
        return static_cast<const zip_reader*>(opaque)->file_.read(offset, static_cast<char*>(buffer), size);
    }

    fs::shared_read_file file_;
    mz_zip_archive archive_{};
    bool is_open_ = false;
};

/// The whole name of an entry; mz_zip_archive_file_stat cuts a long one.
auto read_entry_name(mz_zip_archive& archive, mz_uint index) -> std::string
{
    // Counts the end of the text too.
    const mz_uint size = mz_zip_reader_get_filename(&archive, index, nullptr, 0);
    std::string name(size, '\0');
    mz_zip_reader_get_filename(&archive, index, name.data(), size);
    if(!name.empty())
    {
        name.pop_back();
    }
    return name;
}

auto is_link(const mz_zip_archive_file_stat& stat) -> bool
{
    const bool is_made_by_unix = (stat.m_version_made_by >> ZIP_MADE_BY_SHIFT) == ZIP_MADE_BY_UNIX;
    return is_made_by_unix && ((stat.m_external_attr >> ZIP_FILE_MODE_SHIFT) & ZIP_FILE_TYPE_MASK) == ZIP_FILE_TYPE_LINK;
}

/// Takes the first part off `name` when it is `root_folder`, which is the first entry's when it is still empty. False
/// when the entry lies outside that folder.
auto strip_root_folder(std::string& name, std::string& root_folder) -> bool
{
    const auto separator = name.find('/');
    if(separator == std::string::npos)
    {
        return false;
    }
    const std::string first_part = name.substr(0, separator);
    if(root_folder.empty())
    {
        root_folder = first_part;
    }
    name.erase(0, separator + 1);
    return first_part == root_folder;
}

/// What an archive holds, checked as a whole before anything is written.
struct zip_plan
{
    std::vector<zip_entry> entries;
    std::uint64_t total_size = 0;
    /// Why the archive is refused; empty when it is not.
    std::string error;
};

auto refuse(std::string error) -> zip_plan
{
    zip_plan plan;
    plan.error = std::move(error);
    return plan;
}

auto read_plan(mz_zip_archive& archive, const zip_extract_options& options) -> zip_plan
{
    const mz_uint count = mz_zip_reader_get_num_files(&archive);
    if(count > options.max_entry_count)
    {
        return refuse("The archive holds more than " + std::to_string(options.max_entry_count) + " files.");
    }
    zip_plan plan;
    plan.entries.reserve(count);
    std::string root_folder;
    for(mz_uint index = 0; index < count; ++index)
    {
        mz_zip_archive_file_stat stat{};
        if(!mz_zip_reader_file_stat(&archive, index, &stat))
        {
            return refuse("The archive is damaged.");
        }
        std::string name = read_entry_name(archive, index);
        if(!is_safe_entry_name(name) || is_link(stat))
        {
            return refuse("The archive holds an entry that is not a plain file or folder of its own.");
        }
        if(!stat.m_is_supported || stat.m_is_encrypted)
        {
            return refuse("The archive is encrypted or compressed in a way that cannot be read.");
        }
        if(options.strips_root_folder && !strip_root_folder(name, root_folder))
        {
            return refuse("The archive is not made of one folder.");
        }
        // The root folder itself has no name left.
        if(name.empty())
        {
            continue;
        }
        if(stat.m_uncomp_size > options.max_extracted_size - plan.total_size)
        {
            return refuse("The archive unpacks to more than " + std::to_string(options.max_extracted_size) + " bytes.");
        }
        plan.total_size += stat.m_uncomp_size;
        const bool is_folder = name.back() == '/';
        if(is_folder)
        {
            name.pop_back();
        }
        plan.entries.push_back({index, fs::from_utf8_string(name), stat.m_uncomp_size, is_folder});
    }
    return plan;
}

/// Whether the disk of `folder` has room for `size` bytes; also true where the system does not say.
auto has_room_for(const fs::path& folder, std::uint64_t size) -> bool
{
    fs::error_code error;
    const auto space = fs::space(folder, error);
    return error || space.available >= size;
}

/// Writes the files of a plan, one after another.
class zip_entry_writer
{
public:
    zip_entry_writer(mz_zip_archive& archive,
                     std::uint64_t total_size,
                     const zip_progress& on_progress,
                     const zip_stop_check& should_stop)
        : archive_(archive)
        , total_size_(total_size)
        , on_progress_(on_progress)
        , should_stop_(should_stop)
    {
    }

    /// Empty when the file was written whole, else why not.
    auto write(const zip_entry& entry, const fs::path& path) -> std::string
    {
        const std::string name = fs::to_utf8_string(entry.path);
        fs::error_code error;
        // An archive lists the files of a folder one after another.
        if(fs::path parent = path.parent_path(); parent != parent_folder_)
        {
            fs::create_directories(parent, error);
            parent_folder_ = std::move(parent);
        }
        if(fs::exists(path, error))
        {
            return name + " is already there.";
        }
        stream_.open(path, std::ios::binary | std::ios::trunc);
        if(!stream_)
        {
            return name + " could not be written.";
        }
        entry_size_ = entry.size;
        const std::uint64_t end_size = extracted_size_ + entry.size;
        const bool is_extracted = mz_zip_reader_extract_to_callback(&archive_, entry.index, take_part, this, 0) == MZ_TRUE;
        stream_.close();
        const bool is_written = stream_.good();
        if(is_stopped_)
        {
            return "The extraction was stopped.";
        }
        if(!is_written)
        {
            return name + " could not be written. The disk may be full.";
        }
        // miniz calls an entry without packed bytes extracted whatever size it states.
        const bool is_whole = is_extracted && extracted_size_ == end_size;
        return is_whole ? std::string() : name + " is damaged in the archive.";
    }

private:
    /// Takes the next part of the file that is written. Fewer bytes taken than given end the extraction.
    static auto take_part(void* opaque, mz_uint64 offset, const void* data, std::size_t size) -> std::size_t
    {
        auto& writer = *static_cast<zip_entry_writer*>(opaque);
        if(writer.should_stop_ && writer.should_stop_())
        {
            writer.is_stopped_ = true;
            return 0;
        }
        // The room on the disk and the size limit were checked with the size the archive states.
        const bool is_within_size = offset <= writer.entry_size_ && size <= writer.entry_size_ - offset;
        if(!is_within_size || !writer.stream_.write(static_cast<const char*>(data), std::streamsize(size)))
        {
            return 0;
        }
        writer.extracted_size_ += size;
        if(writer.on_progress_)
        {
            writer.on_progress_(writer.extracted_size_, writer.total_size_);
        }
        return size;
    }

    mz_zip_archive& archive_;
    std::uint64_t total_size_;
    const zip_progress& on_progress_;
    const zip_stop_check& should_stop_;
    std::ofstream stream_;
    /// The folder made last.
    fs::path parent_folder_;
    std::uint64_t entry_size_ = 0;
    std::uint64_t extracted_size_ = 0;
    bool is_stopped_ = false;
};

} // namespace

auto is_safe_entry_name(hpp::string_view name) -> bool
{
    if(!name.empty() && name.back() == '/')
    {
        name.remove_suffix(1);
    }
    return fs::is_portable_relative_path(name);
}

auto extract_zip(const fs::path& archive,
                 const fs::path& folder,
                 const zip_extract_options& options,
                 const zip_progress& on_progress,
                 const zip_stop_check& should_stop) -> std::string
{
    zip_reader reader(fs::make_extended_length_path_if_long(archive));
    if(!reader.is_open())
    {
        return "The file is not a ZIP archive that can be read.";
    }
    const zip_plan plan = read_plan(reader.get(), options);
    if(!plan.error.empty())
    {
        return plan.error;
    }
    // What the archive holds can lie deeper than the paths Windows takes in the ordinary form.
    const fs::path root = fs::make_extended_length_path(folder);
    fs::error_code error;
    fs::create_directories(root, error);
    if(!fs::is_directory(root, error))
    {
        return "The folder " + fs::to_utf8_string(folder) + " could not be made.";
    }
    if(!has_room_for(root, plan.total_size))
    {
        return "The disk has too little free space for the files of the archive.";
    }
    zip_entry_writer writer(reader.get(), plan.total_size, on_progress, should_stop);
    for(const zip_entry& entry : plan.entries)
    {
        const fs::path path = (root / entry.path).make_preferred();
        if(entry.is_folder)
        {
            fs::create_directories(path, error);
            if(!fs::is_directory(path, error))
            {
                return "The folder " + fs::to_utf8_string(entry.path) + " could not be made.";
            }
            continue;
        }
        if(auto failure = writer.write(entry, path); !failure.empty())
        {
            return failure;
        }
    }
    return {};
}

} // namespace unravel::archive
