# Apple Silicon compiler profiles

The Release build uses Apple Clang instrumentation counts for the client and cgame. The server and game module do not use them. To disable profile use, configure with `-DMETAL_PGO=OFF`. Debug builds do not use these flags.

The client profile comes from Crossroads. The cgame profile combines Crossroads (40%) with The Bridge, V2 and Stalingrad (20% each). The weights compensate for the different numbers of frames each map rendered during training. The two modules have separate inputs so they can be built and signed together.

The checked-in profiles retain the earlier multiplayer training where the function name and instrumentation hash match the reference recording. After excluding the updated drawable selection function, the profiles contain 6,457 client records and 1,331 cgame records. The compiler can optimize changed functions without the old counters. Each file contains only records for its target.

## Refreshing the counts

1. On Apple Silicon configure a separate Release directory with `-DMETAL_PGO=GENERATE`. Build and install as in the repository README. Never distribute an instrumented build.
2. Start a separate client process per map with `LLVM_PROFILE_FILE` pointing to an empty per-map directory and a filename pattern of `%m-%p.profraw`. Use a licensed retail game and a local server. This set used eight bots, two views per map, lateral movement, 1920 × 1080, VSync off, uncapped rendering, four frame slots and two drawables. Quit normally to flush both modules.
3. Identify the gameplay profile by its `CG_DrawActiveFrame` count using `xcrun llvm-profdata show --counts --function=CG_DrawActiveFrame`. The other profile contains `R_RadixSort`. Merge the Crossroads client file alone with `xcrun llvm-profdata merge -o client.profdata <raw-file>`.
4. For each cgame input calculate `round(10000000 * targetPercent / activeFrames)`. Use `xcrun llvm-profdata merge -o cgame.profdata` with one `-weighted-input=weight,file` argument per map. Update both files together and check for stale profile diagnostics after a clean Release build.
5. Compare paced gameplay and fixed replay timings on all three priority maps. Verify renderer output, input timing, signing and packaging before replacing a release.

The files contain compiler counters and function identifiers. The game never opens them at runtime. Training used Apple Clang 21 on an M4.
