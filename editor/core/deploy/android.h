#pragma once

#include "assembly_references.h"
#include "deploy_settings.h"

#include <filesystem/filesystem.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

/// Android deploys: the player template beside the editor, the tools that package and install a game,
/// and the devices they install it on.
namespace unravel::deployment
{

/// The player template's folder name under the editor's players/ folder.
constexpr const char* ANDROID_TEMPLATE_NAME = "android-arm64";
/// The processor the game is built for, as a package names the folder of its native libraries.
constexpr const char* ANDROID_ABI = "arm64-v8a";

/**
 * @brief The Android player template beside the editor (cmake/android_player.cmake).
 *
 * The engine build assembles it: the stripped player library, the Gradle project, SDL's Java sources and
 * the .NET runtime, plus a stamp naming the build that made it. Android deploys package it with the game.
 */
struct android_template
{
    /// <editor folder>/players/android-arm64.
    fs::path root;
    std::string engine_version;
    std::string configuration;
    std::string abi;
    std::string dotnet_runtime;
    /// The folder of the unstripped player on the machine that built the template; crashes are symbolized
    /// with it when it exists.
    fs::path symbols_dir;

    /// The Gradle project, which a deploy copies before building it.
    auto get_project_dir() const -> fs::path;
    /// The folder holding libmain.so.
    auto get_player_dir() const -> fs::path;
    /// The folder holding <abi>/libmain.so.sym, the player's symbol table.
    auto get_symbols_dir() const -> fs::path;
    auto get_sdl_java_dir() const -> fs::path;
    /// The .NET runtime: native/ and lib/<framework>/.
    auto get_dotnet_dir() const -> fs::path;
    /// The runtime's managed framework (lib/<framework>): the assemblies a package carries beside the game's data.
    auto get_framework_dir() const -> fs::path;
};

/// A template found, or why there is none.
struct android_template_lookup
{
    android_template found;
    /// Sentences for the Deploy window; empty when the template was found.
    std::string error;

    auto is_found() const -> bool
    {
        return error.empty();
    }
};

/**
 * @brief The template under `root` when it is complete and this editor's build made it.
 *
 * A template from another engine version or configuration is refused: its player would not match the
 * data and scripts the editor deploys.
 */
auto find_android_template(const fs::path& root, const std::string& engine_version, const std::string& configuration)
    -> android_template_lookup;

/// Whose build a profile's Android build folder holds (its Gradle project and the data it packages), kept in a file
/// in it. Every deploy that uses the folder writes the file again, so its write time is when the folder was last
/// used.
struct android_build_owner
{
    /// The project's folder.
    fs::path project;
    std::string profile;
};

/// Writes `owner` into `build_dir`, which is created when missing; false when it cannot be written.
auto write_android_build_owner(const fs::path& build_dir, const android_build_owner& owner) -> bool;

/// The owner `build_dir` names; every field empty for a folder without one, which an older editor made.
auto read_android_build_owner(const fs::path& build_dir) -> android_build_owner;

/**
 * @brief The build folders under `staging` that no deploy needs any more: those whose project folder is gone, and
 * those no deploy used for `lifetime`. A folder an older editor made counts from the last time its Gradle project
 * was set up.
 * @param kept Never listed: the folder of the deploy that asks.
 */
auto find_unused_android_build_dirs(const fs::path& staging, const fs::path& kept, std::chrono::hours lifetime)
    -> std::vector<fs::path>;

/**
 * @brief The application id a project gets when it names none: com.<company>.<product>.
 *
 * Lowercase; other characters become '_' (without runs or edges), a part starting with a digit gets "app"
 * in front, and an empty company or product is "unravel" or "game".
 */
auto make_default_application_id(const std::string& company, const std::string& product) -> std::string;

/// Why `id` is no valid application id, as a sentence; empty when it is one. Valid: two or more parts
/// separated by '.', each starting with a letter and holding only letters, digits and '_'.
auto check_application_id(const std::string& id) -> std::string;

/// The manifest's android:screenOrientation value for `orientation`.
auto get_screen_orientation(android_orientation orientation) -> std::string;

/// A permission the Android settings name, and the manifest permissions it stands for.
struct android_permission_entry
{
    /// Its name in the settings and over MCP: the android_permissions member it is.
    const char* key;
    bool android_permissions::*member;
    /// The manifest names it adds; the second is empty when it adds one.
    std::array<const char*, 2> manifest_names;
};

/// The named permissions of android_permissions, in the order the settings list them.
auto get_android_permission_entries() -> const std::vector<android_permission_entry>&;

/// Why `name` is no valid permission name, as a sentence; empty when it is one. Valid: parts separated
/// by '.', each starting with a letter or '_' and holding only letters, digits and '_'.
auto check_android_permission_name(const std::string& name) -> std::string;

/// The manifest names `permissions` asks for: the named ones, then the others (get_android_permission_name), each
/// once.
auto get_android_permission_names(const android_permissions& permissions) -> std::vector<std::string>;

/// A manifest that holds only the uses-permission elements of `names`, which Gradle merges over the
/// player's manifest.
auto make_android_permissions_manifest(const std::vector<std::string>& names) -> std::string;

/// The manifest in a profile's additions folder (android_deploy_settings::additions), which the build merges into
/// the game's: elements of the application, features, queries, whatever a library asks a game to declare. The
/// folder's other parts are read by the Gradle project (game/android/app/build.gradle.kts): java/ (Java sources),
/// res/ (resources), libs/ (.jar and .aar libraries), jniLibs/<abi>/ (native libraries) and dependencies.txt
/// (libraries Gradle downloads, one Maven coordinate per line).
constexpr const char* ANDROID_ADDITIONS_MANIFEST = "AndroidManifest.xml";

/**
 * @brief The manifest Gradle merges over the player's: the permissions `names` inside the project's own manifest
 * `additions_manifest`, right after its opening manifest tag, so all the project wrote stays as it wrote it. With
 * an empty `additions_manifest` (the project has none) it is make_android_permissions_manifest.
 * @return Empty when `additions_manifest` has no manifest element to take the permissions.
 */
auto make_android_build_manifest(const std::string& additions_manifest, const std::vector<std::string>& names) -> std::string;

/// A device adb lists.
struct android_device
{
    /// What adb -s takes: a USB serial, ip:port, or a wireless debugging service name.
    std::string serial;
    /// "device" when it accepts commands; "unauthorized" until the phone allows this computer, "offline".
    std::string state;
    /// The model: as the phone reports it once it is ready ("SM-S948B"), else as adb lists it, '_' read as
    /// ' '; empty when neither reports one.
    std::string model;
    /// The phone's own serial number (ro.serialno), the same over every connection; empty when unknown.
    std::string hardware_serial;
    /// The name the phone's owner gave it (Settings > About phone, "Nikolay's S26 Ultra"); empty when unknown.
    std::string device_name;
    /// The Android version ("17"); empty when unknown.
    std::string android_version;
    /// The serials of the other connections to the same phone, which merge_android_devices folded in.
    std::vector<std::string> aliases;

    auto is_ready() const -> bool
    {
        return state == "device";
    }

    /// Whether adb reaches it over wireless debugging rather than USB.
    auto is_wireless() const -> bool;

    /// Whether `name` is its serial or the serial of another connection to it.
    auto is_named(const std::string& name) const -> bool;

    /// The name a device list shows first: the phone's own name, else its model, else its serial.
    auto get_name() const -> std::string;
    /// What tells devices apart besides the name: the model (unless it is the name), the Android version,
    /// the connection, and the state when the device is not ready.
    auto get_details() const -> std::string;
    /// The name, then the details.
    auto get_label() const -> std::string;
};

/**
 * @brief The device a deploy or a device command uses, as the Deploy window picks it: the listed device @p requested
 *        names (by its serial or another name it is known by), as that entry's own serial; with nothing requested,
 *        the only ready device. @p requested as it is when it names no listed device, empty when nothing was
 *        requested and not exactly one device is ready.
 */
auto resolve_android_device(const std::vector<android_device>& devices, const std::string& requested) -> std::string;

/// The devices in the output of `adb devices -l`.
auto parse_android_devices(const std::string& adb_output) -> std::vector<android_device>;

/// The shell command (for `adb -s <serial> shell`) that prints a device's serial number, model, Android
/// version and name, as the name=value lines read_android_device_properties reads.
auto get_android_device_properties_command() -> std::string;

/// Reads the output of get_android_device_properties_command into the device. Values the phone does not
/// report leave the device's own; an unset name reads "null" and counts as none.
void read_android_device_properties(const std::string& shell_output, android_device& device);

/**
 * @brief One entry per phone: the ready devices with the same hardware serial become one.
 *
 * adb can reach a phone twice, over USB and wireless debugging, or twice over wireless when its service
 * was announced again ("adb-<serial>-<id> (2)._adb-tls-connect._tcp"). The kept entry is the USB one, then
 * the wireless one with the plain name; the others become its aliases. Devices without a hardware serial
 * stay as they are.
 */
auto merge_android_devices(std::vector<android_device> devices) -> std::vector<android_device>;

/// A phone's wireless debugging service, as `adb mdns services` lists it.
struct wireless_debugging_service
{
    /// The service instance, "adb-<serial>-<id>", with " (2)" after it when the phone announced it again.
    std::string name;
    /// ip:port, what `adb connect` takes.
    std::string address;
};

/// The connect services in the output of `adb mdns services` (name, type and address separated by tabs); the
/// pairing services are left out.
auto parse_wireless_debugging_services(const std::string& adb_output) -> std::vector<wireless_debugging_service>;

/// One line of `adb logcat -v threadtime`.
struct logcat_line
{
    std::string pid;
    /// V, D, I, W, E or F.
    char level{'I'};
    std::string tag;
    std::string message;
};

/// Reads a logcat line into `line`; false for text of another format (the "--------- beginning of"
/// markers).
auto parse_logcat_line(const std::string& text, logcat_line& line) -> bool;

/// The id of the game's process in what `pidof` printed through adb, which ended with `exit_code`: the first id.
/// Empty when the game does not run, and when adb failed and printed an error where the id would be.
auto parse_android_process_id(const std::string& output, int exit_code) -> std::string;

/// A line of a crash report in a device's log: as the log printed it, and its message alone.
struct android_crash_line
{
    std::string text;
    std::string message;
};

/**
 * @brief Picks one process's crash reports out of a device log's crash report lines, which report every process
 * that crashes on the device.
 *
 * A report starts with a line of asterisks and names its process a few lines later ("pid: 123, tid: ..."). Until
 * then its lines are held; they are released when the process is this one, and dropped when it is another.
 */
class android_crash_report_filter
{
public:
    explicit android_crash_report_filter(std::string process);

    /// Takes the next crash report line and returns the lines it releases, in order: none while the report's
    /// process is unknown or another one, the report so far when it names this process, then each line of it.
    auto add(android_crash_line line) -> std::vector<android_crash_line>;

private:
    enum class owner
    {
        unknown,
        this_process,
        other_process,
    };

    std::string process_;
    owner owner_{owner::unknown};
    std::vector<android_crash_line> held_;
};

/// The largest version code Google Play takes.
constexpr std::uint32_t MAX_ANDROID_VERSION_CODE = 2100000000;

/// Why `version_code` cannot name an Android release, as a sentence; empty when it can.
auto check_android_version_code(std::uint32_t version_code) -> std::string;

/// The prefixes of the device lines in the editor's log: the game's own lines, and the device system's
/// lines of the game's process, which the Console hides until asked to show them.
constexpr const char* DEVICE_LOG_PREFIX = "[Device] ";
constexpr const char* DEVICE_SYSTEM_LOG_PREFIX = "[Device System] ";

/**
 * @brief Whether a line of the game's process is the game's own log or the system's report of a crash,
 * rather than the device system's chatter.
 *
 * The game's own log has the tags of the engine, SDL, OpenAL and the Vulkan loader. A crash shows as a
 * fatal line or a Java exception. The rest of the process' log, such as the window system's and the
 * graphics allocator's messages, is the device system's.
 */
auto is_game_log_line(const logcat_line& line) -> bool;

/// The line's text as the Console shows it. The engine's own lines carry their time, level and logger
/// again ("[2026-10-18 20:44:29.426] [info] [Log] text"), which the Console shows anyway, so only the text
/// is kept; other lines come back as they are.
auto get_device_log_message(const logcat_line& line) -> std::string;

/// Where this machine's Android tools are looked for.
struct android_toolchain_search
{
    /// ANDROID_HOME, ANDROID_SDK_ROOT, then the folder Android Studio installs the SDK to.
    std::vector<fs::path> sdk_candidates;
    /// JAVA_HOME, then the JDK bundled with Android Studio, then the JDKs a Linux distribution installed.
    std::vector<fs::path> jdk_candidates;
};

/// The places of this machine: environment variables first, then Android Studio's default folders.
auto get_android_toolchain_search() -> android_toolchain_search;

/// The oldest Java that builds a package: what the template's Gradle and Android Gradle plugin run on.
constexpr int MIN_ANDROID_JAVA_VERSION = 17;

/// The major version in what `java -version` prints ("openjdk version \"21.0.3\" 2024-04-16" is 21, and
/// "java version \"1.8.0_281\"" is 8); 0 when it names none.
auto parse_java_version(const std::string& report) -> int;

/// The major version a JDK's release file gives (its JAVA_VERSION line); 0 for text without one.
auto parse_jdk_release_version(const std::string& release) -> int;

/// The major version of the java executable at a path; 0 when it does not run or names none.
using java_version_probe = std::function<int(const fs::path& java)>;

/// The version of the JDK `java` belongs to, read from the JDK's release file, or asked of `java` itself when the
/// JDK has none: the probe a deploy searches the tools with.
auto get_java_version(const fs::path& java) -> int;

/// The Android tools a deploy runs.
struct android_toolchain
{
    fs::path sdk;
    /// sdk/platform-tools/adb.
    fs::path adb;
    /// The JDK's java executable, which runs Gradle.
    fs::path java;
    /// What is missing, as sentences for the Deploy window; empty when every tool was found.
    std::string error;

    auto is_complete() const -> bool
    {
        return error.empty();
    }
};

/**
 * @brief The first SDK with platform-tools among the candidates, and the first JDK whose Java is at least
 * MIN_ANDROID_JAVA_VERSION: an older one in JAVA_HOME gives way to the one Android Studio bundles. When every
 * Java found is older, the error names the first and its version, since Gradle would fail on it only after the
 * whole deploy cooked.
 */
auto find_android_toolchain(const android_toolchain_search& search, const java_version_probe& get_version) -> android_toolchain;

/// The name of the Gradle distribution a wrapper's properties ask for, "gradle-9.8.1-bin" for a distributionUrl
/// that ends in gradle-9.8.1-bin.zip; empty when the text names none.
auto get_gradle_distribution_name(const std::string& wrapper_properties) -> std::string;

/// Whether Gradle's folder `gradle_home` (GRADLE_USER_HOME, else .gradle in the user's folder) holds the
/// distribution `name`: without it the first build downloads Gradle and everything it builds with.
auto has_gradle_distribution(const fs::path& gradle_home, const std::string& name) -> bool;

/// Gradle's folder on this computer.
auto get_gradle_home() -> fs::path;

/// What a deploy packages and how.
struct android_package_params
{
    android_template player;
    /// The writable copy of the template's Gradle project that Gradle builds in.
    fs::path project_dir;
    /// The deploy folder: the data/ Gradle puts into the package.
    fs::path content_dir;
    std::string application_id;
    std::string name;
    std::string version_name;
    std::uint32_t version_code{1};
    android_orientation orientation{android_orientation::landscape};
    /// The image the launcher icon is made from, and the opaque color behind it.
    fs::path icon_image;
    math::color icon_background{math::color::white()};
    /// The folder the icon's Android resources are written to (write_android_icon), which Gradle packages.
    fs::path icon_dir;
    /// The manifest names of the permissions the game asks for.
    std::vector<std::string> permissions;
    /// The file the build's manifest (make_android_build_manifest) is written to, which Gradle merges.
    fs::path permissions_manifest;
    /// The project's additions folder, whose Java sources, resources and libraries the package takes; empty: none.
    fs::path additions;
    /// The folder with the native libraries the project's scripts use, in a subfolder named after ANDROID_ABI; empty: none.
    fs::path libraries;
    /// How the package trims the runtime's managed framework (assembly_references.h).
    framework_trim trim;
    /// The file the names of the framework files the package leaves out are written to, one a line, which Gradle
    /// reads; empty of names when the framework ships whole.
    fs::path trimmed_framework_list;
    /// A release build, signed with `keystore`; otherwise a debug build, signed with the SDK's debug keystore.
    bool is_release{};
    fs::path keystore;
    std::string key_alias;
};

/// The environment variables the Gradle project reads the signing passwords from.
constexpr const char* KEYSTORE_PASSWORD_VARIABLE = "UNRAVEL_KEYSTORE_PASSWORD";
constexpr const char* KEY_PASSWORD_VARIABLE = "UNRAVEL_KEY_PASSWORD";

/// Signing passwords typed for this editor session. Never saved, logged or put on a command line.
struct android_signing_passwords
{
    std::string keystore;
    /// Empty: the key has the keystore's password.
    std::string key;
};

/// The "NAME=value" entries that hand typed passwords to Gradle, over any set in this process's environment.
/// A typed keystore password without a key password also replaces the key password variable, so an older value
/// in the environment does not sign with the wrong password. Nothing typed: no entries.
auto make_signing_environment(const android_signing_passwords& passwords) -> std::vector<std::string>;

/// The command line that builds the package: the JDK's java running the project's Gradle wrapper.
auto make_gradle_arguments(const android_toolchain& tools, const android_package_params& params)
    -> std::vector<std::string>;

/// The local.properties text that points Gradle at the SDK.
auto make_gradle_local_properties(const fs::path& sdk) -> std::string;

/// The package Gradle writes for a debug or release build of the project in `project_dir`.
auto get_built_package(const fs::path& project_dir, bool is_release) -> fs::path;

/// The app bundle Gradle writes for a release build of the project in `project_dir`, which stores take.
auto get_built_bundle(const fs::path& project_dir) -> fs::path;

/// The native debug symbols Gradle writes for a release build of the project in `project_dir`.
auto get_built_native_symbols(const fs::path& project_dir) -> fs::path;

/// The app bundle a deploy writes beside `package`: the same name with .aab.
auto get_bundle_path(const fs::path& package) -> fs::path;

/// The native debug symbols a deploy writes beside `package`: <package name>-native-debug-symbols.zip.
auto get_native_symbols_path(const fs::path& package) -> fs::path;

/// The command line that runs the adb at `adb` with `arguments` on the device whose serial is `device`.
auto make_adb_command(const fs::path& adb, const std::string& device, std::vector<std::string> arguments)
    -> std::vector<std::string>;

/// The adb arguments that start the game's activity. The game's `run_arguments` go in an extra of the start
/// intent, which the player's activity hands to the game as its command line.
auto make_start_arguments(const std::string& application_id, const std::vector<std::string>& run_arguments)
    -> std::vector<std::string>;

} // namespace unravel::deployment
