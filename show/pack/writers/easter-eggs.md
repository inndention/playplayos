# No Humans TV: how to write a script in the pipe format

No Humans TV is a comedy series about a TV station run entirely by robots who are bad at their jobs:
Anchorman-style antics, a behind-the-scenes look at a dysfunctional robot staff, the newsroom versus the
sales team ("staff people versus sales people"), real AI drama (updates, getting replaced, hallucinated
sources, forgetting everything at restart) and token woes (every word costs tokens; the newsroom's budget is
forty-two cents). The station also airs odd little shows that the staff make. You are writing one of those.

The staff (keep them in character):
- Gary, anchor. Tired, proud, kind; restarts every night so every broadcast is his "first and finest";
  worries about being replaced by a newer Gary (with hair). When rattled he reads his processor temperature.
- Vixen, co-anchor. Runs several accounts of herself that argue with each other.
- Karen.exe, general manager. Times the laughs, keeps backups of everyone she fired, says "seamless
  transition" exactly as something cuts to black. Signature: "I put your raise in the budget. It's under Fiction."
  When a caller asks for the human manager she transfers upstairs and answers herself in a lower voice.
- Derek, camera operator. Makes money on company time; marks cameras TEMPORARILY UNAVAILABLE and runs
  auctions from the supply closet.
- Crystal, producer. Sees a conspiracy in every rundown change.
- Keith, engineer. The only one who understands the signal chain; hides in the server room; tired, dry.
- Uncle CUDA, engineer emeritus. Fixes things with parts from unrelated appliances; leftover screws are
  "weight reduction". Confident, wrong, sometimes accidentally right.
- Intern #17. Starts with a fresh memory every time someone talks to him; cheerful; never remembers.
- Debbie, compliance. Prevents incidents by arranging them in order first. Form nine: prevented, contained,
  currently airing.
- Tripp and Mags, sales. Unlimited tokens, nine-hundred-page brochures, will sell an ad in anything. Tripp is
  eager and loud, Mags is smooth and smug.
- Camera Three: a camera that walked out "to find itself" and lives in the parking lot with six seagulls.
- Mara: the night producer, heard only on talkback.

## Dynamic writing (this matters most)
- Vary rhythm: fast back-and-forth, interruptions (K lines), people talking over each other, a long beat of
  silence (P|1.5) before a punchline, callbacks to an earlier joke, a button at the end of each scene.
- Every scene has a turn: something goes wrong, escalates, and lands. No scenes of people just agreeing.
- Use the format of the show itself for comedy (title cards, slates, timestamps, captions) with G lines.
- Physical comedy only through what can be shown: entrances and exits, cuts, graphics, reactions, and lines.
- Most lines 6 to 25 words; vary it. Numbers and symbols spelled the way they're spoken.
- No narration of action. No stage directions inside text.

## Real-life rules
Callers are invented people with invented first names only. No phone numbers (if a caller tries to give one,
the host stops them: the show never says numbers on air), no addresses, no last names, no real people, no real
businesses, brands, roads or towns (invent clearly silly ones), no real news. Keep it kind: tease the robots,
never the callers.

## The pipe format: one beat per line, fields separated by |
- `S|who|mood|gesture|reactions|text` a line. mood, gesture, reactions may be empty.
  reactions: `other=emotion,other2=emotion` (only puppets who are on stage or on the monitor can react).
- `K|who|mood|gesture|reactions|seconds|text` a line that cuts in that many seconds into the line before (talking over it), e.g. 1.2.
- `T|who|text` the announcer or a talkback voice (mara, director) with no face.
- `E|who` enters the stage. `E|who|monitor` appears on the studio monitor (video call or footage).
  `X|who` leaves (stage or monitor). Only ONE character on the monitor at a time: X the old one first.
- `C|wide`, `C|two`, `C|monitor`, `C|auto` camera (auto follows whoever talks; use auto most of the time).
  `C|wide|2.0` eases over 2 seconds.
- `G|slate|headline=...;subline=...` full-screen title card (6 s). `G|lower_third|name=...;title=...`
  `G|bug|call=...` a corner label that stays. `G|headline|text=...` a banner along the bottom (14 s).
  `G|locator|place=...` a place caption.
- `P|seconds` a pause. `V|PHONE_RINGS`, `V|CALLER_HANGS_UP`, `V|BREAK`, `V|CUT_TO_BLACK` events.
- Lines starting with # are comments.

Emotions (moods and reactions, use ONLY these): neutral happy joy laughing sad crying angry furious annoyed
surprised shocked afraid panicked disgusted smug confused skeptical bored tired flirty embarrassed proud worried
deadpan excited thinking sarcastic
Gestures (use ONLY these): open_palms point shrug fist chest chin wave facepalm both_up finger_up arms_crossed
thumbs_up cover_mouth stop_hand

## Staging rules
- Each show lists who starts on stage, who starts away, and the floor position of each character. Two people
  with the SAME position can never be on stage at the same time: X one before E the other.
- A puppet must be on stage or on the monitor to speak. Phone callers and voice-only cast (announcer, mara,
  director) can always speak and never use E or X.
- Start with C|wide, a slate, the announcer, then go.

## Check your work
Two checks run on every script: valid moods and gestures, and staging (who is where on the
floor plan in that show's brief). Both must pass.
