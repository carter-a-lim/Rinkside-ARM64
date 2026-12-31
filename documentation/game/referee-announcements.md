# Referee penalty announcements

Offline games keep the original whistle, signal and player reaction. Then the broadcast cuts to the referee facing the scorer’s table before the penalty replay. The referee glides to a stop on the centre line, touches the right hip, indicates the penalized side, gives the signal and returns to the mic. The final look away leads into the game’s replay wipe.

The shot and English voice are on by default. Set `NHL_REFEREE_VOICE=0` to keep the picture without speech or `NHL_REFEREE_ANNOUNCEMENTS=0` to use the original presentation. `NHL_MUTE=1` silences speech too. The elevated camera looks down toward the scorer’s side of centre ice and stays wider during the low tripping signal.

## Arena sound

The Mac and Windows Vulkan builds include the same English referee voice. The bank in `offline/presentation/referee.wav` contains original synthetic speech generated with Sound. Windows embeds the WAV as the named resource `RINKSIDE_REFEREE_VOICE` to keep it separate from the numbered rink artwork. Mac loads `Resources/referee.wav` from the app bundle. Playback needs no network connection or system speech service. The 16 kHz mono PCM file and `referee_cues.inc` go together. Each cue gives the first and end sample after the 44-byte WAV header. The recordings use a projected delivery with reduced bass and a presence boost around 1.8 kHz. Each club name leads straight into a single recording of “number” and the whole jersey number. All clubs share the 99 jersey cues. After a 100 ms beat, the referee delivers the call in one continuous phrase, such as “Minor penalty for tripping” or “Major penalty for fighting.” Double minors still use “Four minutes.” High sticking has a full four-minute recording. Other double minors pair “Four minutes” with the matching “for …” cue.

When replacing a team name, record it as the opening of a call with a jersey number. Cut in the gap before “number” and check the result with several different numbers. A shouted name can sound like a different official even at the same volume. For a quick comparison, listen to Philadelphia, Utah and Pittsburgh in sequence near the 13-second mark of the bank.

`MixVoice` runs after `830AB9B0` on the 48 kHz game output. After the whistle, the mixer fades out the original centre channel until the replay wipe. The booth returns with the game’s own replay analysis. Pre-replay lines are omitted so the announcers won’t cue a signal that has already happened. This also attenuates effects mixed only to centre. Crowd and rink effects on the other channels stay live. The front channels carry the direct voice and the surrounds carry the arena reflections. Eight paths return between 43 and 142 ms after the direct sound. They feed one another through a Householder reflection, losing gain and treble on each pass. The mixer runs the tail for up to two seconds. A skip removes the dry voice and lets the echo decay. The jaw follows the dry voice level. The commentary slider controls the original commentary independently. Use `NHL_MIX_DUMP=match.wav` to capture the combined six-channel mix for review.

## When the shot plays

- The game must enter stoppage state 5 with reason 3, commit one supported penalty and present an upright official before the replay cue. The insert handles minors, double minors, majors, misconducts and match penalties. Multiple simultaneous penalties, penalty shots, shootouts, online play, netplay and spectating retain the game’s presentation.
- The simulation applies the penalty and chooses the replay. At the original transition cue, the duration hook in `offline/pwhl/jailbreak.cpp` adds 180 stoppage ticks (six seconds) to both deadline readers if the stance was captured. The game clock remains stopped. The reaction shots and the wipe keep their own timing. A skip, replay or state change ends the insert and cancels speech.
- The render thread reads the committed penalty list from the penalty box at +88, with a six-byte stride and count at +2169. The first four bytes give team, roster slot, infraction and flags. The English names follow the penalty table at `0x839C9A20`. The number comes from the same guest accessor as the jersey stamp. The 32 NHL clubs use names in roster slot order, including Seattle (30) and Vegas (31). Slot 24 is St. Louis and slot 25 is San Jose. The favourite-team menu lists these two in the opposite order. Other clubs fall back to the home or visiting team. A missing number is omitted.
- The render hook at `8361CAE8` uses the shared [Jailbreak](pwhl.md#jailbreak-celebration) skeleton and camera helpers in `offline/presentation/rig.h`. For each stoppage the hook looks for a relaxed upright stance on official 40 from tick 75 until the cut. It favours low hands, level shoulders and a centred neck. Each frame starts from a fresh copy of the selected pose relative to the pelvis. The previous shot’s face, jersey and arm transforms are discarded. The wrists, hands and feet get fresh targets, even if the original gesture was only partly complete. A separate guest buffer holds the staged pose during skinning. The hook restores player visibility and the official’s pointer after submitting the pass. The four-officials renderer lets the native official through during the shot and keeps its mesh cache.
- The hip reach uses the minimum-jerk timing described by [Flash and Hogan](https://pubmed.ncbi.nlm.nih.gov/4020415/). The collar moves with the lifting arm, informed by [Ludewig et al.](https://pubmed.ncbi.nlm.nih.gov/19181982/). The arm and leg solvers preserve limb lengths and keep both blades on the ice. The arms return to a neutral position after the point. Wrist paths in `offline/presentation/signals.h` and the full-body motions in `referee.cpp` follow [Hockey Canada’s referee signals](https://cdn.hockeycanada.ca/hockey-canada/Hockey-Programs/Officiating/Downloads/2024-26-hc-rulebook-e.pdf#page=15) and broadcast examples. Some infractions share a gesture, including the crossed forearms for both interference calls. Fighting and instigating use a stylized raised guard.

## Reviewing the movement

- For tripping, the official turns over the right skate and folds at the hips. The hand starts in front of the knee, sweeps down past the outer shin, follows through and returns forward before the chest rises.
- For high sticking, both fists rise beside the helmet. Checking from behind shows two open palms. Cross-checking uses closed fists. Boarding sends one fist into the open opposite hand.
- For slashing, a straight hand rises beside the helmet. The other forearm comes across the chest. The edge of the hand chops down onto the sleeve near the cuff and rebounds. For elbowing, watch the bent elbow drop into an upturned palm. The arm solver uses the opposing joint positions for both contacts.
- For holding, the official presents the left forearm across the chest with the palm facing down. The right palm rolls down onto the cuff, the fingers close around the sleeve and the hand opens before the arms separate. Holding the stick adds a two-handed grip after the release. See [Hockey Canada’s holding signals](https://cdn.hockeycanada.ca/hockey-canada/Hockey-Programs/Officiating/Downloads/rulebook_casebook_e.pdf#page=16).
- For hooking, the torso stays square. The hands reach to one side, close and pull toward the stomach. Keep the receiving elbow outside the ribs. See [Hockey Canada’s off-ice manual](https://cdn.hockeycanada.ca/hockey-canada/Hockey-Programs/Officiating/Downloads/off_ice_e.pdf#page=32). For unsportsmanlike conduct, the fingertips of the vertical hand meet the centre of the flat horizontal hand.

## Reproduce in Play Now

Launch a local Mac build from the repository root with a disposable profile and your extracted game linked at `out/game`.

```sh
mkdir -p out/evidence
profile=$(mktemp -d "$PWD/out/evidence/referee.XXXXXX")
cd "$profile"
RINKSIDE_GAME="$PWD/../../game" RINKSIDE_PROFILE="$PWD" NHL_FOUR_OFFICIALS=1 NHL_MUTE=0 NHL_MIX_DUMP=match.wav \
NHL_TEST_EVENTS='102:minor:tripping:away;180:penalty-whistle;235:minor:high-sticking:home;290:penalty-whistle' \
../../macos/RinkSide.app/Contents/MacOS/RinkSide >match.log 2>&1
```

For the [Metal 4 build](../macos.md#native-metal-4-direct), add `RINKSIDE_MAC_DIRECT=Metal4` to the launch environment and use `"../../metal4/RinkSide Metal 4.app/Contents/MacOS/RinkSide"` as the executable. Confirm `Live Metal4 Direct ready` in the log.

Play Toronto at Anaheim, leave penalties and replays enabled, and let both calls play through. The test schedules use live ticks. A possession change can end a delayed call before the scripted whistle. Check the `[test-events]` and `[referee]` lines in `match.log`. Expect a single call per qualifying stoppage. In the broadcast view, Toronto (away) should be indicated to screen left and Anaheim (home) to screen right. Compare the spoken market, number and infraction with the penalty card. Expect “Minor penalty” on a two-minute call. Check the original player close-up, the hand at the right hip twice, the sweep below the knee on tripping and the raised hands on high sticking. Watch the wipe and check that the next draw has the usual officials and skaters.

Repeat with `NHL_FOUR_OFFICIALS=0` and `102:minor:hooking;180:penalty-whistle`. Use `minor:holding` and `minor:holding-alt` to check both holding entries, then `minor:holding-stick` to see the release. Plain `minor` requests delay of game. Check the skip button during a call and try `102:penalty-shot:home` as a negative control. With announcements disabled, the standard penalty camera and replay should run without a referee voice.

## Reviewing all 28 penalty entries

Set `NHL_REFEREE_SIGNAL_REEL=1` with `NHL_TEST_EVENTS='102:minor:tripping;180:penalty-whistle'` for one offline test stoppage. The referee cycles through the 28 penalty table entries, starting with both holding entries and holding the stick. The presentation uses the same skater and club for the entire reel. Holding, hooking, tripping and roughing each have two entries, for a total of 24 names. Checking from behind, fighting and spearing should each begin with “Major penalty” after the jersey number. The replay follows the last call.

The reel substitutes the displayed infraction and duration for each shot. It exercises the rendering, animation and sound of each announcement while the rules engine records just the original penalty. Unset `NHL_REFEREE_SIGNAL_REEL` to resume one announcement per stoppage.

To inspect the arms from the side, enable `NHL_OFFICIALS_TRACE=1`. For holding, hooking and slashing, `[signal-joint]` logs the penalty ID, pose time, joint and three pelvis-relative coordinates in metres. The first coordinate points forward, the second up and the third to the official’s right. The left shoulder, elbow and wrist are joints 81, 83 and 86. The right arm uses 112, 114 and 117. Joint 134 is on the little-finger edge of the chopping hand.
