# nn: plain words to a command, on the MCU

A small neural network on the board. It reads a sentence and answers, as words a script can
take, what the sentence asks for. It does not act itself: a script (or a person) does what the
answer says. Owner request 2026-12-10: "a C node with nn name, the model in external memory".

```
nn turn led1 on                                  on led1
nn give me voltage                               get voltage
nn set ch3 limit to 6.5 A                        set ch3_limit 6.5
nn blink relay 2 for 500 ms                      pulse relay2 for 500
nn if voltage is higher than 5V turn off led     off led if voltage > 5
nn switch the fan on when it is over 30 C        on fan if @C > 30
nn what can you control                          list
nn tell me a joke                                unknown
nn toggle pp1 ten times                          toggle pp1 x 10
nn turn off the pump in 5 minutes                off pump after 300000
nn check pp1 and put inverse on pp2              inverse pp2 pp1
nn make pp2 follow pp1                           follow pp2 pp1
nn turn pp2 off if pp1 is on                     off pp2 if pp1 = 1
nn cancel all rules                              cancel
```

## The answer

`ACTION OBJECT [VALUE] [x COUNT] [for MS] [after MS] [if SUBJECT CMP VALUE]`, words parted by one
blank; `follow|inverse OBJECT SOURCE`; `cancel`, `list` alone (2026-12-10: counts, delays,
follow/inverse, cancel, states as condition values: owner "toggle pp1 ten times", "check pp1 and
put inverse on pp2"):

| word | is |
|---|---|
| ACTION | `on` `off` `toggle` `get` `set` `pulse` `list` `follow` `inverse` `cancel`, or `unknown` (not a command) |
| COUNT | toggle / pulse that many times (`ten times` -> `x 10`) |
| after MS | do it MS from now (`in 5 minutes` -> `after 300000`) |
| SOURCE | follow: OBJECT = SOURCE; inverse: OBJECT = not SOURCE |
| OBJECT, SUBJECT | the words naming the thing, as written, joined by `_` (`input voltage` -> `input_voltage`; `led 1` -> `led1`); `-` none; `@V` `@A` `@C` `@%` `@W`: given only by its unit ("if it is over 30 C") |
| VALUE | a number in V, A, C, %, W (`500 mV` -> `0.5`, `20 mA` -> `0.02`) |
| MS | a time in ms (`2 s` -> `2000`; a time without a unit is seconds) |
| CMP | `>` `<` `=`; a state as the value: `is on` -> `= 1`, `is off` -> `= 0` |

The network never learned a device's names: it learned where a name stands in a sentence. So a
new node in /dev, or one renamed, works at once; the names are matched to /dev by whoever reads
the answer (a script with its table of words, e.g. `/cfg/ask.words`: `voltage vin`). A new kind of
action needs new training (below) and a new model file, not new firmware.

## On the board

| | |
|---|---|
| `nn [-v] WORDS...` | the answer and the time it took, as any command (the shell waits; Ctrl-C stops it; nothing runs afterwards); `-v` each word's tag too (`turn/O off/O led1/OBJ`). The first one takes `/user/nn.bin` (work file `/tmp/nn.w`) and makes `/dev/nn`: no setup line needed |
| `nn -m MODEL [-w WORK]` | another model or work file (the work file only when the heap has no room for the rows) |
| `nn` | the model, the last answer |
| `nn -x [-y] WORDS...`, `nn -y` | also do it (above: Acting) |
| `nn -i [-y]` | a chat: each line typed at this shell is a sentence for `nn -x` (`-y`: `nn -x -y`); `y` does what was asked, `n` drops it; `exit` or Ctrl-C leaves (LETS `shell_take()`; owner 2026-12-11) |
| `/dev/nn WORDS...` | as `nn WORDS...` |
| `write /dev/nn TEXT` | starts on TEXT (one write: one sentence; refused while one is worked out) |
| read `/dev/nn` | nothing while it works, then the answer and `\n`; poll() says POLLIN when it is there |

In a script (ArgScript):

```
write /dev/nn turn the pump off when the input voltage drops below 22 V
recv /dev/nn 5000          # waits for the answer; $? its length
take a word                # off
take o word                # pump
take w word                # if
take s word                # input_voltage
take c word                # <
take v word                # 22
```

The model is `/user/nn.bin` by default (`-m` another). A board puts it there as any file (e.g. a
build that packs it into /user, or `dcp`/`ft` over the link); on a board whose /user is an SPI
flash it is read from there piece by piece. The nn task opens its files itself (they are its:
`kill nn` closes them). Typed `nn ...` runs /dev/nn once it exists (as a pin's name does): the
node takes the same command.

To add it to a board: build `opt/nn/nn.c opt/nn/lets.c opt/nn/act.c` with the board, call
`nn_lets_initialize()` once at start (it adds /opt/nn), put `help/nn.txt` among the board's help
cards, and copy `train/nn.bin` to /user/nn.bin. For `nn -x`, a `/cfg/nn.words` (below).

### Acting: `nn -x`

`nn -x WORDS` also does the answer on the board's nodes (act.c; owner 2026-12-10: confirm what
changes something). `get` and `list` at once; `on off toggle set pulse` and rules are said with a
`?` and done by `nn -y` (`nn -x -y WORDS`: at once, for scripts):

```
nn -x pdu channel 1 turn on        on pdu_channel1 / nn: ch1en 1 ? (nn -y does it)
nn -y                              ch1en 1.00 (was 0.00)
nn -x give me voltage              get voltage / vout 23.99
nn -x -y if voltage drops below 22 V turn off all channels
                                   nn: rule: when vout < 22; kill rule stops it
```

The names go to nodes through `/cfg/nn.words` (each board's: `skip pdu board`, `channel# ch#en`,
`all_channels ch1en ... ch8en`, `voltage vout`, `@V vout`); a name not there that is a node in
/dev (`led1`) is that node; else the nodes whose descriptions in `/cfg/nodes` (`desc NODE TEXT`,
LETS help/desc.txt; owner 2026-12-11) have all the name's words (`port_power` -> every port power
node, `port_power2` -> the one with the word 2): the user names a thing by what it is, without
knowing its node. A rule is a task "rule" (reads its subject every 0.25 s, acts when the
condition becomes true); a pulse, a count (`x N`: the first step at once, then one each `for` MS,
500 by default) and a delay (`after MS`) a task "pulse"; follow / inverse a task "follow" (reads
its source every 0.1 s). `cancel` stops every rule, pulse and follow task. -x works in the finished network's memory (no
heap while that is taken: the DiRo6's is small). The help card: help/nn.txt (`help nn`).

### Memory and time

- **Model**: a file, read piece by piece; never in RAM: 44,044 B with V 1024, C 32 (98.0 % of
  unseen sentences right; V 4096, 142 KB: 99.5 %; V 512 C 24, 19 KB: 97.4 %).
- **RAM while it works**: the nn task's `nn_t`, about 520 B (`NN_CMAX` 32), plus 1,280 B for the
  rows between layers when the heap has room. Without that room the rows go to the work file
  (-w; on the DiRo6 /tmp is the 23K256 SPI SRAM). Nothing is kept between sentences but the node's
  ~120 B (model path, work path, the last answer).
- **A small heap** (e.g. a PIC24 with 8 KB RAM and a full router): nn takes ~715 B while it works
  (nn_t ~530, the node ~120, two open files; `top` shows it). If the heap is short, `nn` says
  `nn: no memory` and nothing else is touched.
- **Steps**: the work is about 14 steps per word, each a few ms (one word of one layer, 8
  outputs), so the links and other tasks go on meanwhile; a sentence of 10 words is ~140 steps.
- **Flash**: nn.c + lets.c are ~11 KB of program flash (GB412 and GA606 alike).
- **GA606 boards** (32 KB RAM): the rows always fit in RAM (no work file; their /tmp is RAM
  files of 126 B).

## The network

Integer only (int8 weights, int32 sums, per-output scale `* m >> s`), no floats on the MCU:

1. Words: lower case, cut at blanks and punctuation; `5v` is two words, `led1` one. Each word is
   the sum of 4 rows of a table of V rows (hashes of: the word or `#` for a number, its first 3
   letters, its last 3, its shape like `a9`): unknown words still get rows from their letters.
2. 3 layers, each looking at 3 words (the word, and the words 1, 2, 4 away in layers 1, 2, 3:
   15 words seen by the last layer), C channels, ReLU.
3. The sentence: the highest value of each channel over the words.
4. Heads: each word's tag (O OBJ VAL UNIT COBJ CVAL CUNIT DVAL DUNIT) from its row and the
   sentence; the action and the condition from the sentence.
5. nn.c makes the answer from the tags (units scaled, numbers without floats).

The file's layout is at the top of nn.c.

## Training (on the Mac)

```
cd train
uv venv --python 3.12 .venv && uv pip install --python .venv/bin/python torch numpy
.venv/bin/python train.py            # nn.bin, nn.txt (the scores)
cd .. && make test                   # C == the trainer's integer network, then the answers
```

- `gen.py`: the sentences (`python3 gen.py 30` shows some). Templates of each action in many
  wordings, made-up names among the real ones, typos, upper case, polite words, numbers with
  and without units, rules in both orders (`if A then B`, `B when A`). A new action or wording
  goes here; then train again and copy the new nn.bin.
- `train.py`: trains in float (PyTorch), makes it integer (scales from 8,000 sentences) and
  scores both on 3,000 sentences it never saw; writes nn.bin and nn.txt. `--v` the table's rows
  (1024 default), `--c` the channels.
- `check.py`: the C network (`build/nn-host`) against `nnlib.run_int` on the same file: every
  word's tag, the action and the condition the same, with the rows in RAM and in a work file.
- `test/answers.sh`: sentences and the answers they must get.
- `make test` in this folder: both checks above; LETS's own `make test` builds nn-host and runs
  `test/answers.sh` (no Python needed).

## Files

| file | |
|---|---|
| nn.h, nn.c | the network, the words, the answer: portable C (open/read/lseek/write) |
| lets.c | the LETS command /opt/nn and the node /dev/nn |
| host.c | nn-host: nn.c on the Mac/Linux |
| act.c | `nn -x`: the answer done on the board's nodes |
| train/ | gen.py, nnlib.py (the C parts in Python), train.py, check.py; nn.bin, nn.txt |
| test/answers.sh | the answers |
| ../../help/nn.txt | the help card (`help nn`) |

## Licence

Apache-2.0, as all of LETS (LICENSE, NOTICE), the model `train/nn.bin` too. It was trained only on
the sentences `gen.py` makes: no outside data. `train.py --epochs 14 --seed 1` (train/nn.txt) makes it again (PyTorch on the
CPU; the same numbers on another machine are likely, not certain).
