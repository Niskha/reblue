/**
 * @file    main.cpp
 * @brief   Application entry point, runs ReblueApp through its lifecycle steps.
 *
 * @copyright Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *            All rights reserved.
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include <rex/app/title_app.h>
#include <rex/app/app.h>

#include "reblue_app.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten/wasmfs.h>

#include <cstdio>
#include <cstdlib>

#include "platform/web_files.h"
#endif

namespace {

rex::i32 ReblueMain(ReblueApp &app, const rex::CLIArgList &args) {
#if defined(__EMSCRIPTEN__)
  // In a browser the game files are served at REBLUE_GAME_URL (the page sets
  // it; game/ beside the page by default) and mounted at /game (the page
  // passes --game_data_root /game). Movies and streamed music play once, front
  // to back: streamed, never kept.
  const char *game_url = std::getenv("REBLUE_GAME_URL");
  if (!bd::platform::MountGameFiles("/game", game_url && *game_url ? game_url : "game",
                                    {"movie/", "snd_stream/"})) {
    return 1;
  }
  // Profiles (saves and their settings) persist in the page's origin private
  // file system; everything else under the install root (/) is in memory.
  if (wasmfs_create_directory("/profiles", 0777, wasmfs_create_opfs_backend()) !=
      0)
    std::fprintf(stderr, "web: profiles are not persistent (no OPFS)\n");
#endif
  if (app.Init(args) && !rex::app::IsShutdownRequested()) {
    if (app.HeadlessSetupRequested()) {
      app.RunHeadlessSetup();
    } else if (app.PrepareSetup()) {
      while (app.SetupActive() && app.RunFrame()) {
        app.PresentSetupFrame();
      }
    }
    if (!rex::app::IsShutdownRequested() && app.LaunchTitle()) {
      app.Run();
    }
  }
  const rex::i32 code = app.Shutdown();
  app.RunHandoff();
  return code;
}

} // namespace

REX_TITLE_APP_MAIN(ReblueApp, ReblueMain)
