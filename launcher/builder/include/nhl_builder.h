// C ABI of the nhl-legacy-builder iOS static library (libnhl_builder.a).
// The app shell (shared/app/ios/install_shell.mm) calls nhl_builder_install on
// a background queue and forwards the progress events to the install screen.
#ifndef NHL_BUILDER_H
#define NHL_BUILDER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Result codes returned by nhl_builder_install.
enum {
  NHL_BUILDER_OK = 0,
  NHL_BUILDER_ERROR = 1,
  NHL_BUILDER_CANCELLED = 2,
  NHL_BUILDER_DISK_FULL = 3,
  NHL_BUILDER_BAD_INPUT = 4,
  NHL_BUILDER_BAD_PAYLOAD = 5,
  NHL_BUILDER_UNWRITABLE = 6,
};

// Event kinds passed to the progress callback.
enum {
  NHL_BUILDER_EVENT_STAGE = 0,
  NHL_BUILDER_EVENT_PROGRESS = 1,
};

// kind: NHL_BUILDER_EVENT_STAGE (text is the stage description, fraction 0)
// or NHL_BUILDER_EVENT_PROGRESS (text is the current file, fraction is
// done/total). text is UTF-8 and only valid for the duration of the call.
typedef void (*nhl_builder_progress_fn)(int32_t kind, int32_t stage, int32_t stage_count,
                                        double fraction, uint64_t done, uint64_t total,
                                        const char* text, void* user_data);

// Installs the game from input_path (a raw .iso, or an extracted game folder
// when input_is_folder is non-zero) into the empty out_dir, using
// payload_dir/manifest.toml. cancel_flag may be NULL; when it points at a
// non-zero int32 the install stops at the next chunk or archive file and
// returns NHL_BUILDER_CANCELLED. progress may be NULL.
int32_t nhl_builder_install(const char* input_path, int32_t input_is_folder,
                            const char* out_dir, const char* payload_dir,
                            nhl_builder_progress_fn progress, void* user_data,
                            const int32_t* cancel_flag);

// The last error message on this thread, as a NUL-terminated UTF-8 string.
// The pointer stays valid until the next nhl_builder_install call on the same
// thread.
const char* nhl_builder_last_error(void);

#ifdef __cplusplus
}
#endif

#endif  // NHL_BUILDER_H
