# GM Connected

| Change | Start with |
|---|---|
| League simulation and season advancement | [gmc_fixes.cpp](gmc_fixes.cpp) |
| Schedule periods longer than 2 weeks | [gmc_period.cpp](gmc_period.cpp) |
| Request polling, reply field cache and advance timings | [gmc_perf.h](gmc_perf.h) and [generator sites](../../../tools/codegen/gmc32_sites.py) |
| Draft team selection and missing team sources | [team_source_guards.cpp](team_source_guards.cpp) |
| League member popup | [gmc_members.cpp](gmc_members.cpp) |
| On-ice logo | [gmc_ice.cpp](gmc_ice.cpp) |
| League service tracing | [gmc_trace.cpp](gmc_trace.cpp) |
| 32-team mode | [gmc32.cpp](gmc32.cpp) and [gmc32.h](gmc32.h) |

The 32-team patches also serve offline leagues. Change the [generator](../../../tools/codegen/gmc32_gen.py) and [site list](../../../tools/codegen/gmc32_sites.py) to regenerate the patched source.

## Related projects

Custom roster ratings are recalculated in [Python](../../matchserver/gmc_overall.py) and [Rust](../../rust/crates/matchserver/src/gmconnected/overall_fit.rs).

- [League requests](league_transport.cpp) and [invites](../social/friends_invites.cpp) share the Xbox Live transport.
- [Python league service](../../matchserver/gmconnected.py) and [Rust league service](../../rust/crates/matchserver/src/gmconnected/) handle server state.
- [Launcher leagues](../../../launcher/app/src/gmc_leagues.rs) and [roster selection](../../../launcher/app/src/gmc_roster.rs) run outside the game.
- [Offline franchise](../../../offline/franchise/) covers Be a GM and offline career fixes.

[GM Connected documentation](../../../documentation/online/gm-connected.md)
