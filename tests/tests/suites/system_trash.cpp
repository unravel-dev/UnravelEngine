/*
 * Validation suite for fs::move_to_system_trash, which moves an entry to the trash of the operating system.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "system trash"
 *
 * Pins:
 *   - an entry that does not exist is refused with a reason;
 *   - on Linux, a folder goes whole into the home trash with the record a file manager restores it from, and a
 *     second one of the same name takes a name of its own.
 * On Windows and macOS nothing is moved: the trash there is the user's own.
 */

#include "../tests.h"

#include <base/platform/config.hpp>
#include <filesystem/system_trash.h>

#include <hpp/optional.hpp>

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

using namespace unravel::test;

using namespace unravel;

namespace
{

void test_a_missing_entry_is_refused()
{
    std::string error;
    const bool is_moved = fs::move_to_system_trash(temp_path("unravel_system_trash_no_such_entry"), error);
    check(!is_moved, "an entry that does not exist is not moved");
    check(!error.empty(), "and the reason is told");
}

#if UNRAVEL_PLATFORM_LINUX
auto read_trash_text(const fs::path& path) -> std::string
{
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

/// Points the user's data folder, where the home trash lies, at one of the test's own while it lives.
class scoped_data_home
{
public:
    explicit scoped_data_home(const fs::path& folder)
    {
        if(const char* current = std::getenv(VARIABLE))
        {
            previous_ = current;
        }
        setenv(VARIABLE, folder.c_str(), 1);
    }
    ~scoped_data_home()
    {
        if(previous_)
        {
            setenv(VARIABLE, previous_->c_str(), 1);
        }
        else
        {
            unsetenv(VARIABLE);
        }
    }
    scoped_data_home(const scoped_data_home&) = delete;
    auto operator=(const scoped_data_home&) -> scoped_data_home& = delete;

private:
    static constexpr const char* VARIABLE = "XDG_DATA_HOME";
    hpp::optional<std::string> previous_;
};

void write_project(const fs::path& project, const std::string& text)
{
    fs::error_code ec;
    fs::create_directories(project / "data", ec);
    std::ofstream(project / "data" / "scene.spfb") << text;
}

void test_a_folder_goes_to_the_home_trash()
{
    const auto root = temp_path("unravel_system_trash");
    fs::error_code ec;
    fs::remove_all(root, ec);
    const scoped_data_home data_home(root / "home");
    const auto project = root / "My Game";
    std::string error;

    write_project(project, "first");
    check(fs::move_to_system_trash(project, error), "a folder moves to the trash. " + error);
    check(!fs::exists(project, ec), "it is gone from its place");
    const auto trash = root / "home" / "Trash";
    check(read_trash_text(trash / "files" / "My Game" / "data" / "scene.spfb") == "first", "its files are in the trash");
    const auto info = read_trash_text(trash / "info" / "My Game.trashinfo");
    check(info.find("[Trash Info]\nPath=") == 0 && info.find("/My%20Game\nDeletionDate=") != std::string::npos,
          "with a record of where it was and when it left: " + info);

    write_project(project, "second");
    check(fs::move_to_system_trash(project / "", error), "a second folder of the name moves too. " + error);
    check(read_trash_text(trash / "files" / "My Game.2" / "data" / "scene.spfb") == "second", "under a name of its own");
    check(read_trash_text(trash / "files" / "My Game" / "data" / "scene.spfb") == "first", "the first stays as it was");
    fs::remove_all(root, ec);
}
#endif

void run_system_trash_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_a_missing_entry_is_refused());
#if UNRAVEL_PLATFORM_LINUX
    RUN_CASE(test_a_folder_goes_to_the_home_trash());
#endif
}

} // namespace

REGISTER_TEST_SUITE("system trash", run_system_trash_suite)
