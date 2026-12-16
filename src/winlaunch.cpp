// SLRR 3.0 - started on its own on Windows (double-clicked, no arguments): play.
//
// The exe is a GUI program (no console window; CMakeLists.txt). The game is the folder the exe is
// in when that holds the game (sl\), else ..\SLRR (the project's bin\ beside SLRR\); the city's props
// are drawn by the host, as PLAY-city.bat does. When nothing redirects its output it writes its own
// log: slrr3.log beside the exe in a game folder, logs\engine.log in the project.
#if defined(_WIN32)
#include <windows.h>
#include <io.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

void slrrWinSelfStart(int& argc, char**& argv) {
    if (argc >= 2) return;
    static std::vector<std::string> args;
    static std::vector<char*> av;
    char mod[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, mod, MAX_PATH);
    std::string dir(mod);
    dir = dir.substr(0, dir.find_last_of("\\/"));
    auto isGame = [](const std::string& d) {
        const DWORD a = GetFileAttributesA((d + "\\sl").c_str());
        return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    };
    const bool inGame = isGame(dir);
    const std::string root = inGame ? dir : dir + "\\..\\SLRR";
    const std::string log = inGame ? dir + "\\slrr3.log" : dir + "\\..\\logs\\engine.log";
    if (!inGame) CreateDirectoryA((dir + "\\..\\logs").c_str(), nullptr);
    const HANDLE e = GetStdHandle(STD_ERROR_HANDLE);
    if (!e || e == INVALID_HANDLE_VALUE || GetFileType(e) == FILE_TYPE_UNKNOWN) {
        if (std::freopen(log.c_str(), "w", stdout)) {
            _dup2(_fileno(stdout), _fileno(stderr));
            std::setvbuf(stdout, nullptr, _IOLBF, 4096);
            std::setvbuf(stderr, nullptr, _IONBF, 0);
        }
    }
    // the city's static props drawn by the host (trees, benches, signs, houses): far fewer engine
    // draws near a bundle of trees. (Off for a while: a house front in Valo was drawn with its night
    // mesh on an overcast day; the host now takes day and night from the engine's own switch.)
    if (!std::getenv("SLRR_CITY")) _putenv("SLRR_CITY=1");
    args = {mod, root, "--engine"};
    for (auto& a : args) av.push_back(&a[0]);
    av.push_back(nullptr);
    argc = 3;
    argv = av.data();
    std::fprintf(stderr, "[engine] started on its own: the game in %s, this log in %s\n", root.c_str(), log.c_str());
}
#endif
