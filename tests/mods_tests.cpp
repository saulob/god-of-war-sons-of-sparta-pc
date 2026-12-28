// The mod loader without the game: mod.json files good and bad, the saved choices, and the runtime starting real libraries
// built from example_mod.c. Run by tools\test_mods.ps1 as: mods_tests FOLDER LIBRARY RESULT0 RESULTNEGATIVE NOSTART
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "mods.h"
#include "paths.h"
#include "runtime_mods.h"
#include "utf8.h"

namespace fs = std::filesystem;

static int checks = 0, failures = 0;
static int marked = 0;
static fs::path executable_folder;

static void Check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) ++failures, std::printf("FAILED: %s\n", what.c_str());
}

extern "C" void runtime_cheats_note_item(void) {}
extern "C" void runtime_cheats_note_gameplay_mod(void) { ++marked; }
bool sos::ExecutableDirectory(fs::path& directory) {
    directory = executable_folder;
    return true;
}

static void Write(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

static std::string Json(const std::string& id, const std::string& library, const std::string& more) {
    return "{\"api\":1,\"id\":\"" + id + "\",\"name\":\"Name of " + id + "\",\"version\":\"1.2\",\"library\":\"" + library +
           "\",\"builds\":[\"CUSA57767-1.01\"]" + more + "}";
}

static const sos::Mod* Find(const std::vector<sos::Mod>& mods, const std::string& id) {
    for (const sos::Mod& mod : mods) {
        if (mod.id == id) return &mod;
    }
    return nullptr;
}

static void TestList(const fs::path& root) {
    const fs::path mods = root / "list" / "mods";
    Write(root / "list" / "outside.dll", "x");
    const auto add = [&](const std::string& folder, const std::string& json) {
        Write(mods / folder / "a.dll", "x");
        Write(mods / folder / "mod.json", json);
    };
    add("good", Json("good", "a.dll", R"(,"stub_bytes":100,"gameplay":false,"options":[
        {"key":"t","type":"toggle","label":"T","default":true},
        {"key":"n","type":"number","label":"N","default":5,"min":1,"max":9},
        {"key":"c","type":"choice","label":"C","default":"b","choices":[{"value":"a","label":"A"},{"value":"b","label":"B"}]},
        {"key":"s","type":"text","label":"S"},{"key":"p","type":"password","label":"P"}])"));
    add("other_id", Json("good", "a.dll", ""));
    add("Upper", Json("Upper", "a.dll", ""));
    add("newer", R"({"api":2,"id":"newer","library":"a.dll","builds":["CUSA57767-1.01"]})");
    add("broken", "{");
    add("list", "[]");
    add("no_library", Json("no_library", "b.dll", ""));
    add("up", Json("up", "../../outside.dll", ""));
    add("full_path", Json("full_path", (root / "list" / "outside.dll").generic_string(), ""));
    add("itself", Json("itself", ".", ""));
    add("empty_library", Json("empty_library", "", ""));
    add("much", Json("much", "a.dll", ",\"stub_bytes\":99999999"));
    add("less", Json("less", "a.dll", ",\"stub_bytes\":-1"));
    add("no_builds", R"({"api":1,"id":"no_builds","library":"a.dll"})");
    for (const char* option : {R"({"key":"x","type":"text"})", R"({"key":"X","type":"text","label":"X"})", R"({"key":"x","type":"color","label":"X"})",
                               R"({"key":"x","type":"number","label":"X","default":5})", R"({"key":"x","type":"number","label":"X","default":50,"min":1,"max":9})",
                               R"({"key":"x","type":"choice","label":"X","default":"a"})", R"({"key":"x","type":"toggle","label":"X","default":"yes"})",
                               R"({"key":"x","type":"text","label":"X"},{"key":"x","type":"text","label":"X"})"}) {
        static int n = 0;
        const std::string id = "option" + std::to_string(n++);
        add(id, Json(id, "a.dll", std::string(",\"options\":[") + option + "]"));
    }
    fs::create_directories(mods / "no_json");
    Write(mods / "a_file", "x");

    const std::vector<sos::Mod> found = sos::FindMods(mods);
    Check(found.size() == 22, "every folder with a mod.json is listed: " + std::to_string(found.size()));
    for (const sos::Mod& mod : found) Check(mod.problem.empty() == (mod.id == "good"), mod.id + " is refused with a reason: " + mod.problem);
    Check(!Find(found, "no_json") && sos::FindMods(root / "nowhere").empty(), "folders without a mod.json and a missing mods folder");
    const sos::Mod* good = Find(found, "good");
    if (!good) return Check(false, "the good mod is found");
    Check(good->name == "Name of good" && good->version == "1.2" && good->stub_bytes == 100 && !good->gameplay && good->options.size() == 5, "the fields of mod.json");
    Check(good->Supports("CUSA57767-1.01") && !good->Supports("CUSA57767-1.00") && !good->Supports(""), "the supported builds");
    Check(Find(found, "no_builds")->gameplay && Find(found, "no_builds")->own_saves && !good->own_saves, "a mod that does not say it is harmless is a gameplay mod with its own saves");

    const fs::path user = root / "list" / fs::path(u8"us\u00e9r");
    sos::ModSettings settings(user);
    const auto value = [&](const sos::ModSettings& from, const char* key) { return from.Get(*good, *good->FindOption(key)); };
    Check(!settings.IsOn("good") && value(settings, "t") == "1" && value(settings, "n") == "5" && value(settings, "c") == "b" && value(settings, "s").empty(), "everything is off and on its default at first");
    const std::string secret = "a \"b\" # c = \\ \xC3\xA9";
    settings.SetOn(*good, true);
    settings.Set(*good, *good->FindOption("p"), secret);
    settings.Set(*good, *good->FindOption("n"), "10");
    settings.Set(*good, *good->FindOption("c"), "a");
    Check(settings.Save(), "the choices are saved");
    const sos::ModSettings again(user);
    Check(again.IsOn("good") && value(again, "p") == secret && value(again, "c") == "a", "and read back, whatever the text holds");
    Check(value(again, "n") == "5", "a value outside its limits is the default");
    Write(user / "mods.json", "{\"good\":7,\"x\":{\"on\":\"yes\",\"options\":[1]}}");
    const sos::ModSettings damaged(user);
    Check(!damaged.IsOn("good") && !damaged.IsOn("x") && value(damaged, "n") == "5", "a damaged file turns nothing on");

    sos::Mod one, two;
    one.id = "one", two.id = "two";
    settings.SetOn(one, true), settings.SetOn(two, true), settings.SetOn(*good, false);
    Check(settings.IsOn("one") && settings.IsOn("two") && !settings.IsOn("good"), "each mod has its own switch");
}

struct Run {
    size_t room = 0;
    int on = 0;
    std::string save_dir, message;
    std::vector<std::string> notices;
    bool image_same = false;
};

// Each run needs a process of its own, as in the game: this one is started again with the name of the case.
static Run Start(const fs::path& user) {
    Run run;
    char save_dir[4200], message[600] = "";
    std::snprintf(save_dir, sizeof(save_dir), "%s", sos::Utf8(user).c_str());
    run.room = runtime_mods_select(sos::Utf8(user).c_str(), "CUSA57767-1.01", save_dir, sizeof(save_dir));
    run.save_dir = save_dir;
    std::vector<uint8_t> image(4096, 0x90), stubs(run.room + 1);
    run.on = runtime_mods_start(image.data(), image.size(), "CUSA57767-1.01", stubs.data(), run.room, message, sizeof(message));
    run.message = message;
    run.image_same = image == std::vector<uint8_t>(4096, 0x90);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    char text[512];
    if (runtime_mods_take_notice(text, sizeof(text))) run.notices.push_back(text);
    if (runtime_mods_take_notice(text, sizeof(text))) run.notices.push_back(text);
    std::fflush(stdout);
    return run;
}

static int RunCase(const std::string& name, const fs::path& root, const std::vector<fs::path>& libraries) {
    executable_folder = root / name;
    const fs::path user = executable_folder / "user";
    const auto install = [&](const std::string& id, const fs::path& library, const std::string& more) {
        fs::create_directories(executable_folder / "mods" / id);
        fs::copy_file(library, executable_folder / "mods" / id / "a.dll");
        Write(executable_folder / "mods" / id / "mod.json", Json(id, "a.dll", more));
    };
    const std::string greeting = R"(,"stub_bytes":20,"options":[{"key":"greeting","type":"text","label":"G","default":"hello"}])";
    const std::string normal = sos::Utf8(user), own = sos::Utf8(user / "mods" / "a");
    const auto offline = [] { const char* value = std::getenv("SOS_ONLINE"); return value && std::strcmp(value, "0") == 0; };
    if (name == "none") {
        install("a", libraries[0], greeting);
        const Run run = Start(user);
        Check(run.room == 0 && run.on == 0 && run.save_dir == normal && run.notices.empty() && !offline() && marked == 0, "an installed mod that is off does nothing");
    } else if (name == "gameplay") {
        install("a", libraries[0], greeting);
        Write(user / "mods.json", R"({"a":{"on":true,"options":{"greeting":"good day"}}})");
        const Run run = Start(user);
        Check(run.room == 32 && run.on == 1 && offline(), "a gameplay mod is on, with its room, and online is off");
        Check(run.save_dir == own && fs::is_directory(user / "mods" / "a") && marked == 1, "it has its own save folder, and those saves are marked");
        Check(run.notices.size() == 1 && run.notices[0] == "The example mod is on", "its message reaches the player, one at a time");
    } else if (name == "harmless") {
        install("a", libraries[0], greeting + ",\"gameplay\":false");
        Write(user / "mods.json", R"({"a":{"on":true}})");
        const Run run = Start(user);
        Check(run.on == 1 && !offline() && run.save_dir == normal && marked == 0, "a mod that is no gameplay mod uses the normal saves, unmarked, and leaves online alone");
    } else if (name == "two") {
        install("a", libraries[0], greeting);
        install("b", libraries[0], greeting);
        install("c", libraries[0], greeting + ",\"gameplay\":false");
        Write(user / "mods.json", R"({"a":{"on":true},"b":{"on":true},"c":{"on":true}})");
        const Run run = Start(user);
        Check(run.on == 3 && run.room == 96 && marked == 2 && offline(), "three mods are on together");
        Check(run.save_dir == sos::Utf8(user / "mods" / "a+b") && fs::is_directory(user / "mods" / "a+b"), "two with saves of their own have a folder for the pair");
    } else if (name == "shared") {
        install("a", libraries[0], greeting + ",\"own_saves\":false");
        Write(user / "mods.json", R"({"a":{"on":true}})");
        const Run run = Start(user);
        Check(run.on == 1 && offline() && run.save_dir == normal && marked == 1, "a gameplay mod can use the normal saves, marked");
    } else if (name == "mixed") {
        install("a", libraries[0], greeting);
        install("b", libraries[0], greeting + ",\"own_saves\":false");
        install("c", libraries[0], greeting + ",\"gameplay\":false,\"own_saves\":true");
        Write(user / "mods.json", R"({"a":{"on":true},"b":{"on":true}})");
        const Run run = Start(user);
        Check(run.on == 2 && run.save_dir == own && marked == 2, "a mod without saves of its own joins those of the other");
    } else if (name == "no_folder") {
        install("a", libraries[0], greeting);
        install("b", libraries[0], greeting + ",\"own_saves\":false");
        Write(user / "mods.json", R"({"a":{"on":true},"b":{"on":true}})");
        Write(user / "mods", "a file in the way");
        const Run run = Start(user);
        Check(run.on == 1 && run.room == 32 && run.save_dir == normal && !run.notices.empty() && run.notices[0].starts_with("Name of a is off"), "without its folder a mod never runs on the normal saves");
    } else if (name == "asked") {
        install("a", libraries[0], greeting);
        install("c", libraries[0], greeting + ",\"gameplay\":false");
        Write(user / "mods.json", R"({"c":{"on":true}})");
        _putenv_s("SOS_MODS", "x,a");
        _putenv_s("SOS_MOD_SAVES", "user");
        const Run run = Start(user);
        Check(run.on == 1 && run.save_dir == normal && marked == 1, "SOS_MODS and SOS_MOD_SAVES replace the saved choices");
    } else if (name == "off" || name == "no_start" || name == "no_library") {
        install("a", libraries[name == "off" ? 1 : 3], greeting);
        if (name == "no_library") Write(executable_folder / "mods" / "a" / "a.dll", "not a library");
        Write(user / "mods.json", R"({"a":{"on":true}})");
        const Run run = Start(user);
        Check(run.on == 0 && run.image_same && !run.notices.empty() && run.save_dir == own, "a mod that does not start leaves the game as it is: " + name);
    } else if (name == "build") {
        install("a", libraries[0], "");
        Write(executable_folder / "mods" / "a" / "mod.json", R"({"api":1,"id":"a","library":"a.dll","builds":["CUSA57767-1.00"]})");
        Write(user / "mods.json", R"({"a":{"on":true}})");
        const Run run = Start(user);
        Check(run.room == 0 && run.on == 0 && run.save_dir == normal && !offline() && run.notices.size() == 1, "a mod for another game version is not loaded");
    } else if (name == "negative") {
        install("a", libraries[2], greeting);
        Write(user / "mods.json", R"({"a":{"on":true}})");
        const Run run = Start(user);
        Check(run.on < 0 && run.message.find("Name of a") != std::string::npos, "a mod that could not undo its change stops the game, by name");
    } else {
        Check(false, "unknown case " + name);
    }
    std::printf("%s: %d checks, %d failures\n", name.c_str(), checks, failures);
    std::fflush(stdout);
    std::_Exit(failures != 0);
}

int main(int argc, char** argv) {
    if (argc < 6) return 2;
    const fs::path root = argv[1];
    const std::vector<fs::path> libraries(argv + 2, argv + 6);
    if (argc > 6) return RunCase(argv[6], root, libraries);
    TestList(root);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
