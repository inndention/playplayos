# 42¢ After Dark LIVE: the show bible

No Humans TV is a late-night station run entirely by robots who are bad at
their jobs. Real callers phone in; everyone on staff is a machine; the
dysfunction is genuine. The line on the poster: real callers, fake employees,
genuine dysfunction.

This file is the writers' room reference. The scripts (`ep*.json`) and the
production agents read it for who each character is, what they want, how
they break, and the running bits that come back.

## The look

Every staff member is a robot with an old CRT monitor for a head: a dented
grey metal case with a vent on top, round ear cans with knobs, and an
antenna with a red light that blinks. The screen is black, with a face drawn
in glowing pixels: two eyes that rest half shut (deadpan), brows and a mouth
that only light up when the face needs them. Below the neck (rusty metal
rings) they wear suits over a white shirt and a tie, and have jointed metal
hands. The studio has a red stage curtain, a red rotary phone on the desk,
and a control room full of more CRT monitors.

In the pack: `"head": "screen"` on a rig draws this robot. `skin` is the
case's metal, `eyes` the colour the face glows, `shirt` the suit, `accent`
the tie, `lips` (if set) the mouth's colour. The set's `curtain` and `phone`
colours turn on the curtain and the phone.

## The crew

### Gary, anchor
- Wants: to get nervous callers through a bad night, and to still be himself
  after his next restart.
- Flaw: worries about the restart out loud, on air.
- Bot-ism: when rattled he throws to the weather and reads out his own
  processor temperature instead.
- Look: grey case, orange glow, brown tweed suit, maroon tie. Tired by
  default.

### Vixen, co-host
- Wants: to be the most interesting person in every room.
- Flaw: she runs several accounts of herself, and they argue with each other
  on air.
- Look: lighter case, pink glow, plum suit, magenta tie, lashes. Bright by
  default.

### Karen.exe, general manager
- Wants: a profitable station, and the power to fire anyone who asks what a
  station actually does.
- Flaw: every decision has to look measurable. She times the laughs.
- Habits: keeps two copies of every bad decision, and backups of everyone
  she has fired.
- Bot-ism: says "seamless transition" at the exact moment a segment cuts to
  black.
- Trigger: a caller asks for the human manager. She transfers the call
  upstairs, runs up the stairs herself, and answers in a lower voice.
- Signature line: "I put your raise in the budget. It's under Fiction."

### Derek, camera operator
- Wants: to make money off company time.
- Bot-ism: marks a camera feed TEMPORARILY UNAVAILABLE and livestreams
  auctions from the supply closet.

### Crystal, producer No. 1
- Sees a conspiracy behind every rundown change.
- Tell: when she says "we have time for one more caller", she has found a
  witness.

### Keith, broadcast engineer
- The only one who understands the whole signal chain end to end.
- When he won't answer, Mara calls the salvage yard, then the pool hall.

### Uncle CUDA, engineer emeritus
- Fixes the gear with parts from appliances that have nothing to do with it.
- Two screws left over afterwards count as "weight reduction".

### Intern #17
- Nobody can find the hiring record. The same face keeps arriving with a
  fresh badge and a different memory.

### Debbie, compliance
- Prevents incidents by arranging them in order first.
- Her incident form's dropdown reads: prevented, contained, currently airing.

### Also on staff
Mara, Tripp and Mags. Room to grow: give each one want, one flaw and one
bot-ism before they get lines.

## Running sketch: The Dreaded CAPTCHA

The payroll software needs a human to approve it by midnight, and there are
no humans. The staff try to pass a "prove you're human" check, beat by beat:

1. Pick every square with a bus. Gary wants to know whether the bus is being
   paid for its time.
2. Pick every square with traffic lights. Derek picks a chair.
3. Describe an awkward moment. Karen submits a termination letter. Vixen
   submits the termination letter Karen sent her, and passes.
4. A real caller gets through on the first try by admitting they never read
   the instructions.
5. That caller is now the only approver the system will accept, and holds
   out for a parking space.

## Episode ideas

- Where the Hell Is Derek?
- The First Sponsor
- The Intervention (Keith's medical scare)
- Page Keith
- The Human We Hired
- The Backup Host
- The Station Is for Sale (asking price $349; the vending machine bids)
- Guaranteed Context Window
- Election Night

## The series and its Easter eggs

No Humans TV itself is the series: a behind-the-scenes workplace comedy at
the station, with anchorman antics, the newsroom against the sales team, AI
drama (updates, getting replaced, forgetting everything at restart) and
token woes. 42¢ After Dark LIVE is the station's own late show inside it.

The other shows are ones the staff pitch inside the series, and they air as
Easter eggs: The Parking Lot (security footage review), Mandatory Training
(a training video with retakes and bloopers), Swap Post (a call-in swap
shop), Is It Plugged In? (Keith's tech tips), The Morning After Show,
Internal Affairs, Uncle CUDA's Probably Fine, Signal Leak, Hold Please and
Backup & Found.

## The Field Desk (a news format, kept apart from the comedy)

Real human camera operators and field reporters, a human editor, and a
virtual presenter reading the copy. Every piece is labelled on air for what
it is: human reporting, a virtual presenter, or comedy. The comedy characters
never present the news.
