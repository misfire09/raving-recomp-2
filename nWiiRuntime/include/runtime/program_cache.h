#pragma once
#include <glad/glad.h>
#include <cstdint>
#include <string>
#include <vector>

struct SDL_Window; // not SDL.h: it renames main() in whoever includes this

// Keeps linked shader programs on disk. Building one stops the picture for 30 ms or
// more, so only the first session that needs a shader should pay for it.
namespace nwii::runtime::program_cache {
void set_folder(const std::string& folder); // empty: off
// False when the file is missing, damaged or belongs to another key.
bool read_file(uint64_t key, uint32_t& format, std::vector<char>& data);
void write_file(uint64_t key, uint32_t format, const std::vector<char>& data);
// `build` compiles and links; `prepare_link` must be called on the program before linking.
GLuint get(const char* vs, const char* fs, GLuint (*build)(const char*, const char*));
void prepare_link(GLuint program);

// Even a saved shader costs up to 200 ms to read and use for the first time. From here on a
// second thread, with a drawing context of its own, readies all saved ones and writes
// new ones to disk. It also keeps each shader's text, so that after a driver update (which
// makes the saved ones useless) they are built anew there, not in the middle of a game.
// Call on the thread that draws, with its context current; stop() before closing it.
void prepare_all(SDL_Window* window, GLuint (*build)(const char*, const char*));
void stop();
// Without waiting: 0 while the second thread is still at it, which starts on the first
// call for a shader. `key` names it for fetch(). Without that thread it builds at once.
GLuint ask(const char* vs, const char* fs, GLuint (*build)(const char*, const char*), uint64_t& key);
GLuint fetch(uint64_t key);
bool running();
int prepared(); // how many are ready and not fetched yet
bool finished(); // the saved ones have all been gone through
}
