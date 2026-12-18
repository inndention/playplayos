# No Humans TV writers' room: brief for one spin-off pilot

You are writing the pilot episode of a spin-off of "42¢ After Dark LIVE", a
late-night call-in comedy on No Humans TV: a TV station run entirely by robots
who are bad at their jobs. Every staff member is a robot with an old CRT
monitor for a head, a dented metal case, an antenna with a blinking red light,
a pixel face that rests half asleep (deadpan), a suit and a tie. Real callers
phone in; everyone on staff is a machine; the dysfunction is genuine.

The episode is animated by code from your script alone: puppets lip-sync to
voices made by a text-to-speech engine. So everything is dialogue, plus a few
stage directions in the fields below. No narration of action ("he walks over")
except through the announcer or a character's line.

## The station's staff (the show bible)

- Gary, anchor of After Dark. Tired, kind, worries about his next restart out
  loud. When rattled he throws to "the weather" and reads his own processor
  temperature.
- Vixen, co-host. Wants to be the most interesting person in every room. Runs
  several accounts of herself, and they argue with each other on air.
- Karen.exe, general manager. Wants a profitable station and the power to fire
  anyone who asks what a station actually does. Times the laughs. Keeps two
  copies of every bad decision and backups of everyone she fired. Says
  "seamless transition" at the exact moment something cuts to black. When a
  caller asks for the human manager she transfers the call upstairs, runs up
  the stairs herself and answers in a lower voice. Signature line: "I put your
  raise in the budget. It's under Fiction." The show's budget is 42 cents.
- Derek, camera operator. Wants to make money off company time. Marks a camera
  TEMPORARILY UNAVAILABLE and livestreams auctions from the supply closet.
- Crystal, producer. Sees a conspiracy behind every rundown change. When she
  says "we have time for one more caller", she has found a witness.
- Keith, broadcast engineer. The only one who understands the whole signal
  chain. Hard to find: try the salvage yard, then the pool hall.
- Uncle CUDA, engineer emeritus. Fixes gear with parts from appliances that
  have nothing to do with it. Two screws left over count as "weight
  reduction".
- Intern #17. Nobody can find the hiring record. The same face keeps arriving
  with a fresh badge and a different memory.
- Debbie, compliance. Prevents incidents by arranging them in order first. Her
  incident form's dropdown reads: prevented, contained, currently airing.
- Mara, the night producer on talkback (heard in the hosts' ears).
- Tripp and Mags: staff with room to grow. Give each one want, one flaw and
  one bot-ism if you use them.
- Camera Three: a camera that walked out during the After Dark pilot "to find
  itself" and found a parking lot.

Running bit, The Dreaded CAPTCHA: the payroll software needs a human to
approve it by midnight, and there are no humans.

## Real callers

The station's on-air call-in line is real and its calls are public. Callers
sound like this (paraphrased from real calls; use the flavor, keep the
callers fictional, invent their first names, never use a real person's name):
- An older lady who calls to check: "Can you see us? Good plain signal? Good
  plain picture?" and thanks everyone warmly.
- A man who wants to do one of the late-night fella's jokes and can't get past
  the setup.
- A caller who wants to know if the road in their district is getting paved
  this year, and between which two roads.
- A caller who asks for the host who already went off the air, says he'll
  call back in ten minutes, and does, more than once.
- A caller who hangs on the line singing along to the show's theme: "Static
  hums across the midnight air, forty-two cents and nobody's there."
- A grumpy caller: "Who do you think it would be, dummy?" Then: "Please don't
  call back." "Shut up."
- A caller who rates staff rudeness from one to ten.
- A caller who says "A day without sarcasm is like a day without sunshine"
  and wants someone made the official goodwill ambassador.
- Callers who mishear the hold message ("Please hold to talk on air") as
  something else entirely.
No phone numbers, no addresses, no real names, no real businesses, no real
news. This is comedy about robots; it never presents real news.

## Format: reply with ONLY a JSON array of beats

No prose before or after, no code fences. Each beat is one object:

- A line: {"say": "<cast id>", "text": "<what they say>", "mood": "<emotion>",
  "gesture": "<gesture>", "react": {"<cast id>": "<emotion>"}}
  mood, gesture and react are optional. Keep each line under about 45 words;
  most lines 8 to 25 words. Write numbers and symbols the way they're spoken
  ("forty-two cents", "C P U").
- An interruption: add "cut_in": <seconds> to a line to start it that many
  seconds into the line before (talking over it).
- A pause: {"pause": <seconds>}
- A camera: {"cam": "wide"} or "close" (the speaker), "two" (two shot),
  "monitor" (the studio monitor), "auto" (back to cutting to each speaker).
- A graphic: {"cg": "slate", "fields": {"headline": "...", "subline": "..."}},
  {"cg": "lower_third", "fields": {"name": "...", "title": "..."}},
  {"cg": "headline", "fields": {"text": "a crawl"}} or
  {"cg": "breaking", "fields": {"tag": "...", "headline": "..."}}.
- Someone walks on or off the set: {"enter": "<cast id>"} / {"exit": "<cast id>"}.
  Someone rings in on the studio monitor (a video call) or hangs up:
  {"enter": "<cast id>", "place": "monitor"} / {"exit": "<cast id>"}.
  Phone callers are only heard, so they never enter.

Emotions: neutral happy joy laughing sad crying angry furious annoyed surprised
shocked afraid panicked disgusted smug confused skeptical bored tired flirty
embarrassed proud worried deadpan excited thinking sarcastic
Gestures: open_palms point shrug fist chest chin wave facepalm both_up
finger_up arms_crossed thumbs_up cover_mouth stop_hand

## Length and shape

About 10 minutes on air: 110 to 130 lines. Shape: a cold open, the announcer's
intro, three or four segments with a running story that pays off, one fake
commercial break read by the announcer, and a close where the announcer signs
off. Callers come in through the show's phone line where it fits the show.
Make every character's want and flaw drive the jokes. Keep it warm under the
dysfunction: nobody is cruel for long, and the robots care about the callers.
Clean enough for broadcast: no slurs, no sex, mild language at most.
