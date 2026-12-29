/*
 * Validation suite for reading ZIP archives (editor/core/archive).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "zip archive"
 *
 * The editor extracts archives it downloaded, so what they hold is not trusted. This pins:
 *   - stored and deflated files, folders and empty files come out as they went in, below long paths too, and the
 *     progress ends at the size of them all;
 *   - the folder that holds everything can be left out, and an archive without one is then refused;
 *   - a name that leads out of the folder on any system, a link, an encrypted entry and an unknown compression refuse
 *     the whole archive before anything is written;
 *   - damage is found: a wrong checksum, a wrong size, a cut file, a file that is no archive;
 *   - the limits hold, a file that is already there is kept, and an extraction stops when it is asked to.
 */

#include "../tests.h"
#include "zip_fixture.h"

#include <archive/zip_extract.h>

#include <cstdio>
#include <fstream>
#include <string>

using namespace unravel::test;

namespace
{

using namespace unravel::archive;

/// "unravel " a thousand times, and what deflate makes of it.
constexpr int DEFLATED_TEXT_REPEATS = 1000;
const std::string DEFLATED_TEXT_BYTES("\xed\xc5\xb1\x0d\x00\x20\x08\x00\xb0\x57\x78\xcd\x81\x8d\x30\x98\xc0\xfd\x1e\x62"
                                      "\xbb\x74\xfa\x9e\xcd\x8a\xb1\x6d\xdb\xb6\x6d\xdb\xb6\x6d\xdb\xb6\x6d\xfb\xe3\x1f",
                                      40);
/// The system and the attributes of a symbolic link made on Unix.
constexpr std::uint16_t MADE_BY_UNIX = 3 << 8;
constexpr std::uint32_t LINK_ATTRIBUTES = 0120777u << 16;

auto make_deflated_text() -> std::string
{
    std::string text;
    for(int index = 0; index < DEFLATED_TEXT_REPEATS; ++index)
    {
        text += "unravel ";
    }
    return text;
}

auto make_deflated_entry(const std::string& name) -> zip_fixture_entry
{
    return {name, make_deflated_text(), ZIP_DEFLATED, DEFLATED_TEXT_BYTES};
}

auto read_file(const fs::path& path) -> std::string
{
    std::ifstream stream(fs::make_extended_length_path(path), std::ios::binary);
    return fs::read_stream_str(stream);
}

void write_file(const fs::path& path, const std::string& content)
{
    fs::error_code error;
    fs::create_directories(path.parent_path(), error);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(content.data(), std::streamsize(content.size()));
}

auto is_there(const fs::path& path) -> bool
{
    fs::error_code error;
    return fs::exists(path, error);
}

/// Extracts an archive of `bytes` into a new folder of the case.
struct extraction
{
    fs::path folder;
    std::string error;

    extraction(const std::string& name, const std::string& bytes, const zip_extract_options& options = {})
        : folder(temp_path("zip_archive_" + name) / "out")
    {
        const fs::path archive = folder.parent_path() / "in.zip";
        write_file(archive, bytes);
        error = extract_zip(archive, folder, options);
    }

    auto wrote_nothing() const -> bool
    {
        fs::error_code ec;
        return !is_there(folder) || fs::is_empty(folder, ec);
    }
};

void test_extracts_files_and_folders()
{
    std::printf("test_extracts_files_and_folders\n");
    const std::string long_part(60, 'n');
    const std::string long_name = long_part + "/" + long_part + "/" + long_part + "/" + long_part + "/" + long_part + "/deep.txt";
    const std::string bytes = make_zip({{"data/", ""},
                                        {"data/plain.txt", std::string("plain\0text", 10)},
                                        {"data/empty.txt", ""},
                                        {"hollow/", ""},
                                        make_deflated_entry("other/made/on the way.txt"),
                                        {long_name, "deep"}});
    const fs::path folder = temp_path("zip_archive_files") / "out";
    const fs::path archive = folder.parent_path() / "in.zip";
    write_file(archive, bytes);
    std::uint64_t last_size = 0;
    std::uint64_t last_total = 0;
    const std::string error = extract_zip(archive,
                                          folder,
                                          {},
                                          [&](std::uint64_t extracted_size, std::uint64_t total_size)
                                          {
                                              check(extracted_size >= last_size, "the progress never goes back");
                                              last_size = extracted_size;
                                              last_total = total_size;
                                          });
    check_eq(error, "", "the archive is extracted");
    check(read_file(folder / "data" / "plain.txt") == std::string("plain\0text", 10), "a stored file");
    check(is_there(folder / "data" / "empty.txt") && read_file(folder / "data" / "empty.txt").empty(), "an empty file");
    fs::error_code ec;
    check(fs::is_directory(folder / "hollow", ec), "an empty folder");
    check(read_file(folder / "other" / "made" / "on the way.txt") == make_deflated_text(),
          "a deflated file, in folders the archive does not list");
    check_eq(read_file(folder / long_name), "deep", "a file below a path longer than 260 characters");
    const std::size_t expected_size = 10 + make_deflated_text().size() + 4;
    check(last_size == expected_size && last_total == expected_size, "the progress ends at the size of all files");
}

void test_root_folder()
{
    std::printf("test_root_folder\n");
    zip_extract_options options;
    options.strips_root_folder = true;
    const extraction listed("root", make_zip({{"Sample-main/", ""}, {"Sample-main/data/a.txt", "a"}, {"Sample-main/b.txt", "b"}}), options);
    check_eq(listed.error, "", "an archive of one folder is extracted");
    check(read_file(listed.folder / "data" / "a.txt") == "a" && read_file(listed.folder / "b.txt") == "b",
          "what the folder holds comes out without it");
    check(!is_there(listed.folder / "Sample-main"), "the folder itself is left out");
    const extraction two("two_roots", make_zip({{"one/a.txt", "a"}, {"two/b.txt", "b"}}), options);
    check(!two.error.empty() && two.wrote_nothing(), "an archive of two folders is refused");
    const extraction loose("loose_file", make_zip({{"one/a.txt", "a"}, {"b.txt", "b"}}), options);
    check(!loose.error.empty() && loose.wrote_nothing(), "an archive with a file beside its folder is refused");
}

void test_unsafe_names()
{
    std::printf("test_unsafe_names\n");
    for(const char* name : {"a", "a/b.txt", "a/", "a b/c d.txt", "..a/..b", ".gitignore", "a/.agents/b", "\xc3\xa9.txt"})
    {
        check(is_safe_entry_name(name), std::string("a plain name is taken: ") + name);
    }
    const std::string unsafe_names[] = {
        "",     "/",     "/etc/a", "../a",     "a/../../b", "a/..",    "..",      ".",       "./a",
        "a//b", "a//",   "C:/a",   "a:stream", "a\\b",      "..\\a",   "\\\\a\\b", "a\nb",    std::string("a\0b", 3),
        "a.",   "a /b",  "a?b",    "NUL",      "a/nul.txt", "Com1.cfg",
    };
    for(const std::string& name : unsafe_names)
    {
        check(!is_safe_entry_name(name), "an unsafe name is refused: " + name);
    }
    const extraction outside("outside", make_zip({{"good.txt", "good"}, {"../evil.txt", "evil"}}));
    check(!outside.error.empty() && outside.wrote_nothing(), "one unsafe name refuses the whole archive");
    check(!is_there(outside.folder.parent_path() / "evil.txt"), "nothing is written outside the folder");
    zip_extract_options options;
    options.strips_root_folder = true;
    const extraction stripped("outside_stripped", make_zip({{"root/a.txt", "a"}, {"root/../../evil.txt", "evil"}}), options);
    check(!stripped.error.empty() && stripped.wrote_nothing(), "nor one behind the folder that is left out");
}

void test_unreadable_entries()
{
    std::printf("test_unreadable_entries\n");
    zip_fixture_entry link{"link", "/etc/passwd"};
    link.made_by = MADE_BY_UNIX;
    link.external_attributes = LINK_ATTRIBUTES;
    const extraction linked("link", make_zip({{"a.txt", "a"}, link}));
    check(!linked.error.empty() && linked.wrote_nothing(), "an archive with a link is refused");
    zip_fixture_entry encrypted{"secret.txt", "secret"};
    encrypted.flags = 1;
    const extraction locked("encrypted", make_zip({{"a.txt", "a"}, encrypted}));
    check(!locked.error.empty() && locked.wrote_nothing(), "an encrypted archive is refused");
    zip_fixture_entry unknown{"new.txt", "new"};
    unknown.method = 93;
    const extraction other("method", make_zip({{"a.txt", "a"}, unknown}));
    check(!other.error.empty() && other.wrote_nothing(), "an unknown compression is refused");
}

void test_damage()
{
    std::printf("test_damage\n");
    zip_fixture_entry checksum = make_deflated_entry("a.txt");
    checksum.checksum_error = 1;
    check(!extraction("checksum", make_zip({checksum})).error.empty(), "a wrong checksum is found");
    zip_fixture_entry larger = make_deflated_entry("a.txt");
    larger.size_error = -7000;
    const extraction understated("understated", make_zip({larger}));
    check(!understated.error.empty(), "a file larger than the archive states is refused");
    check(read_file(understated.folder / "a.txt").size() <= make_deflated_text().size() - 7000,
          "and no more than the stated size is written");
    zip_fixture_entry smaller = make_deflated_entry("a.txt");
    smaller.size_error = 1;
    check(!extraction("overstated", make_zip({smaller})).error.empty(), "a file smaller than the archive states is refused");
    zip_fixture_entry hollow{"a.txt", ""};
    hollow.size_error = 5000;
    check(!extraction("hollow", make_zip({hollow})).error.empty(), "a file with a size but no bytes is refused");
    const std::string whole = make_zip({make_deflated_entry("a.txt"), {"b.txt", "b"}});
    check(!extraction("cut", whole.substr(0, whole.size() / 2)).error.empty(), "a cut archive is refused");
    check(!extraction("text", "<!DOCTYPE html><html></html>").error.empty(), "a web page is no archive");
    check(!extraction("nothing", "").error.empty(), "an empty file is no archive");
    check(!extract_zip(temp_path("zip_archive_missing") / "none.zip", temp_path("zip_archive_missing") / "out").empty(),
          "a file that is not there is no archive");
}

void test_limits()
{
    std::printf("test_limits\n");
    const std::string bytes = make_zip({{"a.txt", "1234"}, {"b.txt", "5678"}});
    zip_extract_options options;
    options.max_extracted_size = 8;
    options.max_entry_count = 2;
    check_eq(extraction("limits_met", bytes, options).error, "", "an archive at the limits is extracted");
    options.max_extracted_size = 7;
    const extraction large("limits_size", bytes, options);
    check(!large.error.empty() && large.wrote_nothing(), "one byte more is refused");
    options.max_extracted_size = 8;
    options.max_entry_count = 1;
    const extraction many("limits_count", bytes, options);
    check(!many.error.empty() && many.wrote_nothing(), "one file more is refused");
}

void test_keeps_files_and_stops()
{
    std::printf("test_keeps_files_and_stops\n");
    const fs::path folder = temp_path("zip_archive_kept") / "out";
    const fs::path archive = folder.parent_path() / "in.zip";
    write_file(archive, make_zip({{"a.txt", "new"}}));
    write_file(folder / "a.txt", "old");
    check(!extract_zip(archive, folder).empty(), "a file that is already there ends the extraction");
    check_eq(read_file(folder / "a.txt"), "old", "and is kept");
    check(!extraction("twice", make_zip({{"a.txt", "one"}, {"a.txt", "two"}})).error.empty(), "two files of one name are refused");

    const fs::path stopped = temp_path("zip_archive_stopped") / "out";
    write_file(archive, make_zip({{"a.txt", "first"}, {"b.txt", "second"}, {"c.txt", "third"}}));
    int asked = 0;
    const std::string error = extract_zip(archive,
                                          stopped,
                                          {},
                                          {},
                                          [&asked]()
                                          {
                                              return ++asked == 2;
                                          });
    check(!error.empty() && is_there(stopped / "a.txt") && !is_there(stopped / "c.txt"), "an extraction ends when asked to");
}

void run_zip_archive_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_extracts_files_and_folders());
    RUN_CASE(test_root_folder());
    RUN_CASE(test_unsafe_names());
    RUN_CASE(test_unreadable_entries());
    RUN_CASE(test_damage());
    RUN_CASE(test_limits());
    RUN_CASE(test_keeps_files_and_stops());
}

} // namespace

REGISTER_TEST_SUITE("zip archive", run_zip_archive_suite)
