#include <hpp/filesystem.hpp>

#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
int failures = 0;

void check(bool condition, const std::string& what)
{
	if(!condition)
	{
		++failures;
		std::cout << "FAILED: " << what << std::endl;
	}
}

#if defined(__APPLE__)
/// Sets HOME for a test and puts the earlier value back.
class scoped_home
{
public:
	explicit scoped_home(const char* value)
	{
		const char* current = std::getenv("HOME");
		has_previous_ = current != nullptr;
		previous_ = has_previous_ ? current : "";
		set(value);
	}
	~scoped_home()
	{
		set(has_previous_ ? previous_.c_str() : nullptr);
	}
	scoped_home(const scoped_home&) = delete;
	auto operator=(const scoped_home&) -> scoped_home& = delete;

private:
	static void set(const char* value)
	{
		if(value)
		{
			setenv("HOME", value, 1);
		}
		else
		{
			unsetenv("HOME");
		}
	}

	std::string previous_;
	bool has_previous_ = false;
};

void test_persistent_path_on_macos()
{
	const fs::path in_home = fs::path("Library") / "Application Support";
	{
		const scoped_home home("/Users/someone");
		check(fs::persistent_path() == "/Users/someone" / in_home, "the folder is in the user's home");
	}
	for(const char* value : {static_cast<const char*>(nullptr), ""})
	{
		const scoped_home home(value);
		const fs::path folder = fs::persistent_path();
		check(folder.is_absolute() && folder.parent_path().filename() == "Library",
			  "without HOME the folder is in the account's home: " + folder.string());
	}
}
#endif

void test_persistent_path()
{
	const fs::path folder = fs::persistent_path();
	check(folder.is_absolute(), "the folder does not depend on the current one: " + folder.string());
}
} // namespace

auto run_filesystem_tests() -> int
{
	failures = 0;
	test_persistent_path();
#if defined(__APPLE__)
	test_persistent_path_on_macos();
#endif
	std::cout << "filesystem: " << (failures == 0 ? "passed" : "FAILED") << std::endl;
	return failures;
}
