/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * An independent tester's attack on ArgScript v2, judged by the approved spec (not by the code).
 * It reuses as_test.c's fakes (nodes, the message port /drn/193, clock, scheduler) by including
 * it, and adds its own cases. Build and run:
 *
 *   cc -std=c99 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -fsanitize=address,undefined \
 *      -include argscript/test/as_prelude.h -Iinclude argscript/test/as_attack.c \
 *      argscript/argscript.c lib/args.c -o build/as_attack && ./build/as_attack
 *
 * A FAIL here is a finding (or a spec-silent choice the owner may want to settle): each case names
 * the approved item it checks.
 */

#define main as_test_main
#include "as_test.c"
#undef main

/* a file script: its text in the test file `jumps` (8 KB, editable while it runs) */
static void file_run(const char *text, const char *name, int argc, char *argv[])
{
	reset();
	snprintf(jumps_script, sizeof(jumps_script), "%s", text);
	argscript_run(name, "jumps", argc, argv);
}

static void chk_file(const char *what, const char *text, int argc, char *argv[], uint64_t ms, const char *want)
{
	file_run(text, "f", argc, argv);
	run_tasks(ms);
	expect(what, out, want);
}

/* a server script with messages already queued */
static void chk_port(const char *what, const char *script, uint64_t ms, const char *want)
{
	argscript_start("t", script);
	run_tasks(ms);
	expect(what, out, want);
}

/* ------------------------------ case / of ------------------------------- */
static void a_case(void)
{
	check("case: hex value against decimal of (spec 1)", "case 0x01\nof 1\necho one\nend", 5, "[echo one]");
	check("case: text of among numbers", "case zoom\nof 1 2 zoom\necho z\nelse\necho no\nend", 5, "[echo z]");
	check("case: empty value matches of \"\" (spec 2)", "case $none\nof \"\"\necho empty\nelse\necho bad\nend", 5,
	      "[echo empty]");
	check("case: a value with blanks is one word", "set s \"a b\"\ncase $s\nof a b\necho bad\nof \"a b\"\necho ab\nend",
	      5, "[echo ab]");
	check("case: of with a variable", "set k 3\ncase 3\nof $k\necho k\nend", 5, "[echo k]");
	check("case: nested case, the inner end does not close the outer",
	      "case 1\nof 1\n  case 2\n  of 1\n    echo bad\n  of 2\n    echo inner\n  end\n  echo still\nof 2\n  echo bad\nend\necho out",
	      5, "[echo inner][echo still][echo out]");
	check("case: nested if/else in a matched of",
	      "case 2\nof 1\necho bad\nof 2\nif 0\necho bad\nelse\necho else\nend\necho tail\nof 3\necho bad\nelse\necho bad\nend",
	      5, "[echo else][echo tail]");
	check("case: no of at all", "case 1\nend\necho after", 5, "[echo after]");
	check("case: missing end", "case 1\nof 2\necho x", 5, "{-as line 3: missing end}");
	check("case: float of 1.0 matches 1", "case 1\nof 1.0\necho f\nend", 5, "[echo f]");
	check("case: comments on case / of / else / end",
	      "case 2   # the type\nof 1   # one\necho bad\nof 2   # two\necho two\nelse   # other\necho bad\nend   # done", 5,
	      "[echo two]");
	/* spec-silent: what an `else if` means inside a case, and an `of` after the else */
	check("case: else if inside a case (spec-silent; behaves as plain else?)",
	      "case 5\nof 1\necho one\nelse if 0\necho elseif-ran\nend", 5, "{-as line 4: else without if}");
	check("case: of after else (spec-silent)", "case 5\nof 1\necho one\nelse\necho e\nof 5\necho five\nend", 5,
	      "{-as line 6: of without case}");
	check("case: in a loop, every round from the jump cache",
	      "set i 0\nwhile $i < 6\nset i $i + 1\ncase $i\nof 1 3 5\necho odd\nof 2\necho two\nelse\necho $i\nend\nend",
	      5, "[echo odd][echo two][echo odd][echo 4][echo odd][echo 6]");
}

/* ------------------------------- else if -------------------------------- */
static void a_elseif(void)
{
	check("else if: first true, the bad conditions after it are not evaluated",
	      "if 1\necho a\nelse if 1 bogus\necho bad\nelse\necho bad\nend", 5, "[echo a]");
	check("else if: with and / in",
	      "set m 5\nif $m < 0\necho neg\nelse if $m in 1..4 or $m == 9\necho low\nelse if $m in 5..8 and $m != 6\necho mid\nend",
	      5, "[echo mid]");
	check("else if: nested if with its own else inside a branch",
	      "set a 2\nif $a == 1\necho one\nelse if $a == 2\nif 0\necho bad\nelse\necho inner\nend\necho two\nelse\necho bad\nend",
	      5, "[echo inner][echo two]");
	check("else if: a bad condition when reached", "if 0\necho a\nelse if 1 ==\necho b\nend", 5,
	      "{-as line 3: bad argument}");
	{
		char want[256] = "";
		for (int n = 1; n <= 8; n++) {
			char b[32];
			snprintf(b, sizeof(b), "[echo %s]", n % 4 == 1 ? "a" : n % 4 == 2 ? "b" : n % 4 == 3 ? "c" : "d");
			strcat(want, b);
		}
		check("else if: a chain in a loop (jump cache) picks right every round",
		      "set n 0\nrepeat 8\nset n $n + 1\nset r $n % 4\nif $r == 1\necho a\nelse if $r == 2\necho b\n"
		      "else if $r == 3\necho c\nelse\necho d\nend\nend",
		      5, want);
	}
	check("else if: a second plain else (spec-silent)", "if 0\necho a\nelse\necho b\nelse\necho c\nend", 5,
	      "{-as line 5: else without if}");
	check("if: no condition at all (spec-silent)", "if\necho never\nend\necho after", 5, "{-as line 1: bad argument}");
}

/* --------------------------- words and values --------------------------- */
static void a_words(void)
{
	check("words: empty value in a comparison both sides", "if $e == $e\necho same\nend\nif $e\necho bad\nend", 5,
	      "[echo same]");
	check("words: set from an empty variable", "set x $e\necho [$x]", 5, "[echo []]");
	check("words: a value \"==\" is data, the written == the operator", "set o ==\nif $o == ==\necho yes\nend", 5,
	      "[echo yes]");
	check("words: a value \"and\" is data", "set a and\nif $a == and\necho yes\nend\nif 1 $a 1\necho bad\nend", 5,
	      "[echo yes]{-as line 5: bad argument}");
	check("words: a value with # passes a shell line whole", "set h \"a # b\"\necho $h", 5, "[echo a # b]");
	check("words: a value with blanks written to a node keeps them", "set s \"x  y\"\nwrite fb $s", 5, "");
	expect("words: ... the node got", file_b, "x  y");
	/* no second expansion: a message holding "$k" stays "$k" */
	reset();
	msg(0, 'A', "24 6b");
	chk_port("words: no second expansion of a value", "set k bad\nrecv /drn/193\ntake t text\necho $t\nif $t == \"$k\"\necho bad\nend",
		 5, "[echo $k]");
	check("words: quoted word with a reference inside", "set n 5\nset s \"n is $n\"\necho $s", 5, "[echo n is 5]");
	check("words: math on a value with a blank", "set s \"1 2\"\nset x $s + 1", 5, "{-as line 2: not a number}");
	check("words: value from a variable that looks typed is still a pack item (spec-silent)",
	      "set x u16:5\nsend /hex $x", 5, "[hex 00 05]");
}

/* ------------------------ built-in $0..$9 and $# ------------------------ */
static void a_args(void)
{
	{
		char *argv[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9"};
		chk_file("args: all nine, $10 is $1 then 0", "echo $0 $# $1 $5 $9 $10\n", 9, argv, 5, "[echo f 9 1 5 9 10]");
	}
	{
		char *argv[] = {"zoom", ""};
		chk_file("args: an empty argument counts, is one word",
			 "echo $#\nif $2 == \"\"\necho empty2\nend\ncase $1\nof zoom\necho z\nend\nif $# == 2\necho two\nend\n", 2,
			 argv, 5, "[echo 2][echo empty2][echo z][echo two]");
	}
	chk_file("args: missing ones are empty, $? starts at 0", "echo [$3] [$?] $#\n", 0, NULL, 5, "[echo [] [0] 0]");
	check("args: math on a missing argument stops", "set x $1 + 1", 5, "{-as line 1: not a number}");
	check("args: $0 of a run child is its task (doc: the script's name, its task)",
	      "run kid kid\nwait 5\nexit\n:kid\necho $0", 10, "[echo kid]");
	{
		char *argv[] = {"a b", "c"};
		chk_file("args: run copies the arguments", "run kid kid\nwait 5\nexit\n:kid\necho $# $1\n", 2, argv, 10,
			 "[echo 2 a b]");
	}
	check("args: $# in a keyword line", "if $# == 0\necho none\nend", 5, "[echo none]");
}

/* ------------------------------- comments ------------------------------- */
static void a_comments(void)
{
	check("comment: after set text", "set x 5 # five\necho [$x]", 5, "[echo [5]]");
	check("comment: after math (five words left)", "set x 1 + 2   # sum\necho $x", 5, "[echo 3]");
	check("comment: after a tab", "echo a\t# c", 5, "[echo a]");
	check("comment: # at the line end", "echo a #", 5, "[echo a]");
	check("comment: #$a is no comment, $a expanded", "set a 7\necho #$a", 5, "[echo #7]");
	check("comment: frame's #$c2 in a shell line", "set c2 20\nframe ttyS1 1 00 #$c2 00 00", 5,
	      "[frame ttyS1 1 00 #20 00 00]");
	check("comment: $# alone", "echo $# x", 5, "[echo 0 x]");
	check("comment: a#b and #b", "echo a#b #b", 5, "[echo a#b #b]");
	check("comment: in quotes is text", "echo \"x # y\" z # c", 5, "[echo \"x # y\" z]");
	check("comment: on if / goto / label", "goto l   # go\necho bad\n:l   # here\nif 1 == 1   # yes\necho in\nend", 5,
	      "[echo in]");
	check("comment: indented whole-line", "repeat 1\n    # inside\n    echo x\nend", 5, "[echo x]");
	check("comment: a quote in a word before it (spec-silent)", "echo it\"s # c", 5, "[echo it\"s]");
}

/* --------------------------- numbers and math --------------------------- */
static void a_math(void)
{
	check("int32: max + 1 wraps", "set x 0x7FFFFFFF + 1\necho $x", 5, "[echo -2147483648]");
	check("int32: min - 1 wraps", "set x -2147483648 - 1\necho $x", 5, "[echo 2147483647]");
	check("int32: product wraps", "set x 46341 * 46341\nset y 65536 * 65536\necho $x $y", 5,
	      "[echo -2147479015 0]");
	check("int32: min / -1 and % -1 do not trap", "set x -2147483648 / -1\nset y -2147483648 % -1\necho $x $y", 5,
	      "[echo -2147483648 0]");
	check("int32: negative division truncates", "set a -7 / 2\nset b 7 / -2\nset c -7 % -3\necho $a $b $c", 5,
	      "[echo -3 -3 -1]");
	check("int32: big sums exact", "set a 2000000000 + 147483647\nset b 99999999 + 1\nset c 1000000 * 1000\necho $a $b $c",
	      5, "[echo 2147483647 100000000 1000000000]");
	check("hex: upper X, letters, minus", "set a 0XfF + 0\nset b -0x10 + 0\nset c 0x10 - 0x20\necho $a $b $c", 5,
	      "[echo 255 -16 -16]");
	check("hex: 0x alone is no number", "set a 0x + 1", 5, "{-as line 1: not a number}");
	check("hex: 0x1G is no number", "set a 0x1G + 1", 5, "{-as line 1: not a number}");
	check("hex: 0xFFFFFFFF & 0xFF", "set a 0xFFFFFFFF & 0xFF\nset b -1 & 0xFF\necho $a $b", 5, "[echo 255 255]");
	check("decimal: leading zero is not octal, + sign", "set a 010 + 0\nset b +5 + 1\necho $a $b", 5, "[echo 10 6]");
	check("float: mixed", "set a 1 / 3.0\nset b 2.0 * 3\nset c 1e3 + 1\nset d 0.1 + 0.2\necho $a $b $c $d", 5,
	      "[echo 0.3333333 6 1001 0.3]");
	check("float: result whole again is int", "set a 2.5 * 2\nset b $a + 2147483640\necho $b", 5, "[echo 2147483645]");
	check("float: / by 0.0", "set a 1 / 0.0", 5, "{-as line 1: divide by zero}");
	check("& |: flags", "set a 0x80 | 0x01\nset b 5 & 3\nset c 1.9 & 1\necho $a $b $c", 5, "[echo 129 1 1]");
	check("itoa: zero, negative zero", "set a 0 - 0\nset b -0 + 0\necho $a $b", 5, "[echo 0 0]");
	check("itoa: $? negative", "fail\necho $?", 5, "[fail][echo -1]");
	/* u32 values over INT32_MAX: math as float is documented; comparison? */
	check("u32: 4294967295 != 4294967294 (spec 5: integer, u32 fields)",
	      "if 4294967295 == 4294967294\necho EQUAL\nelse\necho differ\nend", 5, "[echo differ]");
	check("u32: 2147483647 < 2147483648", "if 2147483647 < 2147483648\necho less\nelse\necho NOT-LESS\nend", 5,
	      "[echo less]");
	check("u32: of 4294967295 does not match 4294967294",
	      "case 4294967294\nof 4294967295\necho WRONG\nelse\necho right\nend", 5, "[echo right]");
	check("numbers: 1e3 == 1000, 1.0 == 1", "if 1e3 == 1000 and 1.0 == 1\necho yes\nend", 5, "[echo yes]");
	check("numbers: text vs number compare as text", "if 10 > 9a\necho bad\nelse\necho text\nend", 5, "[echo text]");
}

/* -------------------------------- set ----------------------------------- */
static void a_set(void)
{
	check("set: no name", "set", 5, "{-as line 1: bad variable}");
	check("set: name only is empty", "set x 3\nset x\necho [$x]", 5, "[echo []]");
	check("set: 8-letter name", "set abcdefgh 1", 5, "{-as line 1: bad variable}");
	check("set: $abcdefgh is not $abcdefg (doc: 1 to 7 letters)", "set abcdefg 5\necho [$abcdefgh]", 5,
	      "[echo []]");
	check("set: _name", "set _a 1\necho $_a", 5, "[echo 1]");
	check("set: + + + is an error", "set x + + +", 5, "{-as line 1: not a number}");
	check("set: ** is text", "set x 1 ** 2\necho $x", 5, "[echo 1 ** 2]");
	check("set: quoted operator is text", "set x 1 \"+\" 2\necho $x", 5, "[echo 1 + 2]");
	check("set: text cut at 23", "set x 123456789012345678901234567890\necho $x", 5,
	      "[echo 12345678901234567890123]");
	check("set: a 4-word line with an op is text", "set x 1 +\necho [$x]", 5, "[echo [1 +]]");
}

/* ----------------------------- in / and / or ---------------------------- */
static void a_logic(void)
{
	check("in: bounds inclusive, hex, negative, float",
	      "if 0 in 0..2 and 2 in 0..2 and 0x20 in 0x20..0x7E and -5 in -5..-1\nif 1.5 in 1..2\necho ok\nend\nend", 5,
	      "[echo ok]");
	check("in: out of range, reversed, empty, text",
	      "if 3 in 0..2 or 1 in 5..1 or $e in 0..9 or abc in 0..9\necho bad\nelse\necho none\nend", 5, "[echo none]");
	check("in: range from a variable", "set r 0..2\nif 1 in $r\necho yes\nend", 5, "[echo yes]");
	check("in: no range word", "if 1 in\necho bad\nend", 5, "{-as line 1: bad argument}");
	check("in: bad LO", "if 1 in x..2\necho bad\nend", 5, "{-as line 1: bad argument}");
	check("and/or: left to right, no precedence", "if 1 or 0 and 0\necho bad\nelse\necho lr\nend", 5, "[echo lr]");
	check("and/or: 0 and 1 or 1", "if 0 and 1 or 1\necho yes\nend", 5, "[echo yes]");
	check("and/or: four terms (16 words a line)", "if 1 == 1 and 2 > 1 or 0 and 5 in 1..9\necho yes\nend", 5, "[echo yes]");
	check("and/or: trailing and", "if 1 and\necho bad\nend", 5, "{-as line 1: bad argument}");
	check("and/or: two terms without and", "if 1 1\necho bad\nend", 5, "{-as line 1: bad argument}");
	check("and/or: while with and", "set i 0\nset j 0\nwhile $i < 5 and $j < 3\nset i $i + 1\nset j $j + 1\nend\necho $i $j",
	      5, "[echo 3 3]");
	check("and/or: truth terms", "set x 1\nset y 0\nif $x and $y\necho bad\nend\nif $x or $y\necho or\nend", 5,
	      "[echo or]");
}

/* ------------------------- labels: goto and run ------------------------- */
static void a_labels(void)
{
	check("label: :a is not :ab", "goto a\n:ab\necho ab\n:a\necho a", 5, "[echo a]");
	check("label: goto :name is not found (one spelling, spec 8)", "goto :a\n:a\necho a", 5, "{-as line 1: not found}");
	check("label: goto out of nested loops, then a loop works",
	      "repeat 2\nwhile 1\nif 1\ngoto out\nend\nend\nend\n:out\nrepeat 2\necho r\nend", 5, "[echo r][echo r]");
	check("label: goto into a skipped block", "goto in\nif 0\n:in\necho in\nend", 5,
	      "[echo in]{-as line 5: end without block}");
	check("label: run with a label from a variable", "set l kid\nrun k $l\nwait 3\nexit\n:kid\necho kid", 10, "[echo kid]");
	check("label: run to a missing label", "run k nowhere", 5, "{-as line 1: not found}");
	check("label: goto in a loop many times (cache)",
	      "set n 0\n:top\nset n $n + 1\nif $n < 50\ngoto top\nend\necho $n", 20, "[echo 50]");
}

/* ------------------------------ message port ---------------------------- */
static void a_port(void)
{
	reset();
	msg(0, 'A', "01 02 03 04");
	chk_port("take: cursor and @N",
		 "recv /drn/193\ntake a u8\ntake b u16\ntake c u8 @0\ntake d u16\ntake e u8\necho $a $b $c $d $e $?", 5,
		 "[echo 1 515 1 515 4 1]");

	reset();
	msg(0, 'A', "01 02 03");
	chk_port("take: a u16 with one byte left: empty, -1, cursor stays",
		 "recv /drn/193\ntake a u16\ntake a u8 @2\ntake b u16\necho [$b] $?\ntake c u8 @2\necho $c $?", 5,
		 "[echo [] -1][echo 3 1]");

	reset();
	msg(0, 'A', "01");
	chk_port("take: @N past the end, then on", "recv /drn/193\ntake a u8 @200\necho [$a] $?\ntake b u8\necho [$b] $?", 5,
		 "[echo [] -1][echo [] -1]");

	reset();
	msg(0, 'A', "05 61 62");
	chk_port("take: str8 longer than the message", "recv /drn/193\ntake s str8\necho [$s] $?\ntake c u8\necho $c", 5,
		 "[echo [] -1][echo 5]");

	reset();
	msg(0, 'A', "00 07");
	chk_port("take: str8 of length 0", "recv /drn/193\ntake s str8\necho [$s] $?\ntake c u8\necho $c", 5,
		 "[echo [] 1][echo 7]");

	reset();
	msg(0, 'A', "7a 6f 6f 6d 20 69 6e 0d 0a");
	chk_port("take: word in a text line with a line end (zoom in\\r\\n)",
		 "recv /drn/193\ntake a word\ntake b word\nif $b == in\necho in\nelse\necho NOT-in\nend", 5, "[echo in]");

	reset();
	msg(0, 'A', "20 20 61 01 62 7f 0a");
	chk_port("take: text with control bytes", "recv /drn/193\ntake t text\necho [$t] $?", 5, "[echo [a.b.] 7]");

	reset();
	msg(0, 'A', "c0 20 00 00 80 00 00 00 80 00 00 00 80 00 ff ff 80");
	chk_port("take: f32 -2.5, u32 0x80000000, i32 min, i16 min, u16 max, i8 min",
		 "recv /drn/193\ntake a f32\ntake b u32\ntake c i32 @4\ntake d i16 @8\ntake e u16\ntake f i8\n"
		 "echo $a $b $c $d $e $f",
		 5, "[echo -2.5 2147483648 -2147483648 -32768 0 -128]");

	{
		const char *items[] = {"i8:-128", "i16:-32768", "u32:4294967295", "u32:0x80000000", "i32:-1", "f32:-2.5",
				       "f32:0x10", "f32:1e3", "u8:256", "300", "-1", "u16:-1", "i8:200", "f32:4294967295"};
		for (unsigned i = 0; i < sizeof(items) / sizeof(items[0]); i++) {
			char sc[64];
			snprintf(sc, sizeof(sc), "send /hex %s", items[i]);
			check("pack item (printed)", sc, 5, NULL);
			printf("     pack %-16s -> %s\n", items[i], out);
		}
	}
	check("pack: edges, big-endian (two lines: 95 characters a line)",
	      "pack i8:-128 i16:-32768 u32:4294967295 u32:0x80000000 i32:-1 f32:-2.5\n"
	      "send /hex f32:0x10 f32:1e3 u8:256 300 -1",
	      5,
	      "[hex 80 80 00 ff ff ff ff 80 00 00 00 ff ff ff ff c0 20 00 00 41 80 00 00 44 7a 00 00 00 2c ff]");
	/* a line over 95 characters is cut silently: here u16:1234 becomes u16:123 */
	check("long line: a cut send line must not send other data",
	      "send /hex str8:am.atg.pelco u16:0x0100 u8:1 str8:Camera str8:abcdefghijklmnopqrstuvwxyz u16:1234", 5,
	      "{-as line 1: line too long}");
	check("pack: str8 with a blank (quoted, from a variable)", "set s \"a b\"\nsend /hex \"str8:a b\" str8:$s str8:", 5,
	      "[hex 03 61 20 62 03 61 20 62 00]");
	check("pack: unknown type", "send /hex u24:5", 5, "{-as line 1: not a number}");
	check("pack: word / text are take only", "send /hex word:x", 5, "{-as line 1: bad argument}");
	check("pack: exactly 160 bytes ok, 161 too long",
	      "repeat 16\npack u32:1 u32:2 u16:3\nend\nsend /hex\necho $?\nrepeat 16\npack u32:1 u32:2 u16:3\nend\npack 1",
	      5, NULL);
	verify("pack: 160 ok then 161 too long", strstr(out, "[echo 160]{-as line 9: message too long}") != NULL, out);

	/* the one-buffer rule */
	reset();
	msg(0, 'A', "05 06");
	msg(0, 'B', "07");
	chk_port("one buffer: take after send is gone; the next recv brings a message again",
		 "recv /drn/193\ntake a u8\nsend /drn/193 0x85\nrecv /drn/193\ntake b u8\necho $a $b\nsend /drn/193 0x87\n"
		 "take c u8",
		 5, "[>A 85][echo 5 7][>B 87]{-as line 8: message gone}");

	reset();
	msg(0, 'A', "09");
	chk_port("one buffer: an answer packed before recv is cleared by recv",
		 "pack 1 2 3\nrecv /drn/193\ntake a u8\nsend /drn/193 0x80 $a\nwait 1", 5, "[>A 80 09]");

	reset();
	msg(0, 'A', "01");
	msg(0, 'B', "02");
	chk_port("AUTO: an answer after two recvs goes to the last sender",
		 "recv /drn/193\nrecv /drn/193\nsend /drn/193 0x80\nwait 1", 5, "[>B 80]");

	/* recv MS */
	reset();
	chk_port("recv 0: no message, -1 at once", "recv /drn/193 0\necho $?\nwhen\nwait 1", 5, "[echo -1][@0]");
	reset();
	msg(20, 'A', "01");
	chk_port("recv 50, a message at 20", "recv /drn/193 50\necho $?\nwhen\nwait 1", 100, "[echo 1][@20]");
	reset();
	chk_port("recv with MS from a variable", "set t 30\nrecv /drn/193 $t\necho $?\nwhen\nwait 1", 100, "[echo -1][@31]");
	reset();
	chk_port("recv with MS not a number (spec-silent: waits for ever?)", "recv /drn/193 abc\necho $?", 200, "");
	reset();
	msg(0, 'A', "01");
	chk_port("recv: after a timeout the port is still held, the next recv works",
		 "recv /drn/193 0\nrecv /drn/193 0\necho $?\nrecv /drn/193 0\necho $?\nport\nwait 1", 5,
		 "[echo -1][echo -1][port open]");

	/* port closing */
	reset();
	msg(0, 'A', "01");
	chk_port("close: at an error", "recv /drn/193\nset x a + 1", 5, "{-as line 2: not a number}");
	verify("close: at an error, closed", !port_open, "closed");
	reset();
	msg(0, 'A', "01");
	chk_port("close: at the script's last line (keyword)", "recv /drn/193\ntake a u8", 5, "");
	verify("close: at the end, closed", !port_open && port_closes == 1, "closed once");
	reset();
	argscript_start("srv", "recv /drn/193");
	argscript_start("t", "wait 5\nkill srv\nwait 1\nas2");
	run_tasks(10);
	argscript_start("srv2", "recv /drn/193 0\necho $?");
	run_tasks(20);
	expect("kill: a new server after kill gets the port (spec: closes at end)", out, "[as2][echo -1]");
	port_open = false;
}

/* -------------------------- the as_words overflow -------------------------- */
/* a keyword line whose words fill the line exactly, then one empty word */
static void a_line_edge(void)
{
	char script[256];
	char want[64];

	for (int pad = 85; pad < 96; pad++) {
		printf("     line edge: pad %d\n", pad);
		/* "set v " + $a (23) + " " + $a (23) + " x...x" + " $e": words grow by expansion */
		char lit[96];
		memset(lit, 'x', (size_t)pad - 50);
		lit[pad - 50] = '\0';
		snprintf(script, sizeof(script), "set a 12345678901234567890123\nset v $a $a %s \"\"\necho ok", lit);
		check("line edge (no report)", script, 5, NULL);
	}
	snprintf(want, sizeof(want), "%s", "survived");
	verify("line edge: words filling the line, then an empty word (ASan)", true, want);
}

/* --------------------------- jump cache attacks --------------------------- */
static void a_jumps(void)
{
	/* nested blocks with break and case; computed in C */
	{
		char want[512] = "";
		for (int i = 1; i <= 10; i++) {
			char b[32] = "";
			if (i % 3 == 0) {
				snprintf(b, sizeof(b), "[echo three %d]", i);
			} else if (i % 2 == 0) {
				int k = 0;
				for (; k < 5; k++) {
					if (k == i % 4)
						break;
				}
				snprintf(b, sizeof(b), "[echo even %d %d]", i, k);
			} else {
				snprintf(b, sizeof(b), "[echo odd %d]", i);
			}
			strcat(want, b);
		}
		check("jump cache: nested while / repeat / case / break, 10 rounds",
		      "set i 0\nwhile $i < 10\nset i $i + 1\nset m $i % 3\nset h $i % 2\ncase $m\nof 0\necho three $i\nelse\n"
		      "if $h == 0\nset k 0\nset q $i % 4\nrepeat 5\nif $k == $q\nbreak\nend\nset k $k + 1\nend\necho even $i $k\n"
		      "else\necho odd $i\nend\nend\nend",
		      20, want);
	}

	/* labels after an edit: per the doc the running script keeps its places; it must not crash, and a
	   restart sees the new text */
	file_run("set n 0\n:top\nset n $n + 1\nwait 10\nif $n < 3\ngoto top\nend\necho n $n\n", "e", 0, NULL);
	run_tasks(5);
	snprintf(jumps_script, sizeof(jumps_script), "%s",
		 "# an edit puts a long comment before everything, moving the label\nset n 100\n:top\nset n $n + 1\n"
		 "wait 10\nif $n < 103\ngoto top\nend\necho edited $n\n");
	run_tasks(100);
	printf("     (edited while running: %s)\n", out);
	out[0] = '\0';
	file_run(jumps_script, "e", 0, NULL);
	run_tasks(100);
	expect("jump cache: a restart after an edit runs the new text", out, "[echo edited 103]");

	/* the same `if` taken / not taken alternately, with 9 other jumps evicting the cache between */
	check("jump cache: eviction, alternating ifs",
	      "set i 0\nwhile $i < 6\nset i $i + 1\nset p $i % 2\nif $p\necho odd\nelse\necho even\nend\n"
	      "if 0\nend\nif 0\nend\nif 0\nend\nif 0\nend\nif 0\nend\nif 0\nend\nif 0\nend\nif 0\nend\nif 0\nend\nend",
	      20, "[echo odd][echo even][echo odd][echo even][echo odd][echo even]");
}

/* ----------------------------- time budget ----------------------------- */
static unsigned ticks_a, ticks_b;

static void a_budget(void)
{
	char d[128];

	/* two busy scripts and a script that waits 10 ms: equal shares, and the waiter keeps its time */
	reset();
	argscript_start("a", "while 1\ntick\nend");
	argscript_start("w", "repeat 5\nwait 10\nwhen\nend");
	run_tasks(0);
	ticks_a = tick_calls;
	argscript_start("b", "while 1\ntick\nend");
	tick_calls = 0;
	run_tasks(60);
	ticks_b = tick_calls;
	snprintf(d, sizeof(d), "a alone %u commands in one call; a+b %u in 60 rounds; waiter %s", ticks_a, ticks_b, out);
	verify("budget: the waiter wakes every 10 ms beside two busy loops",
	       strcmp(out, "[@10][@20][@30][@40][@50]") == 0, d);
	(void)ticks_a;
}


/* ------------------------- more: repeat, MS, shares ------------------------- */
static void a_more(void)
{
	char d[160];

	check("repeat: 40000 rounds (doc: N rounds)", "set n 0\nrepeat 40000\nset n $n + 1\nend\necho $n", 5000, "[echo 40000]");

	/* the clock is microseconds in 32 bits: an MS over ~71.6 min */
	reset();
	chk_port("recv: MS 4300000 (72 min) times out", "recv /drn/193 4300000\necho $?\nwhen\nwait 1", 4400000,
		 "[echo -1][@4300001]");

	reset();
	chk_port("recv: MS 4000000 (66 min) times out", "recv /drn/193 4000000\necho $?\nwhen\nwait 1", 4100000,
		 "[echo -1][@4000000]");

	/* two busy scripts share the CPU equally */
	reset();
	argscript_start("a", "while 1\nta\nend");
	argscript_start("b", "while 1\ntb\nend");
	run_tasks(3);
	unsigned na = 0, nb = 0;
	for (const char *p = out; (p = strstr(p, "[t")) != NULL; p += 3) {
		na += (p[2] == 'a');
		nb += (p[2] == 'b');
	}
	snprintf(d, sizeof(d), "a %u, b %u commands in 4 rounds", na, nb);
	verify("budget: two busy scripts get equal shares", na > 0 && nb > 0 && na * 10 > nb * 9 && nb * 10 > na * 9, d);
}

/* --------------- every script block of docs/argscript.md, verbatim --------------- */
static char doc_blocks[16][1024];

static void a_docs(void)
{
	static char md[65536];
	FILE *f = fopen("docs/argscript.md", "r");

	if (f == NULL) {
		verify("docs: read docs/argscript.md (run from LETS's root)", false, "not found");
		return;
	}
	md[fread(md, 1, sizeof(md) - 1, f)] = '\0';
	fclose(f);

	int n = 0;
	for (char *p = md; (p = strstr(p, "```text\n")) != NULL && n < 16;) {
		p += 8;
		char *e = strstr(p, "```");
		if (e == NULL)
			break;
		/* syntax summaries and transcripts are no scripts */
		if (*p != '>' && *p != '-' && strncmp(p, "set NAME", 8) != 0 && strncmp(p, "while COND", 10) != 0 &&
		    strncmp(p, "run TASK", 8) != 0 && strncmp(p, "# comment", 9) != 0) {
			snprintf(doc_blocks[n], sizeof(doc_blocks[n]), "%.*s", (int)(e - p), p);
			n++;
		}
		p = e + 3;
	}

	for (int i = 0; i < n; i++) {
		char name[64];
		reset();
		msg(0, 'A', strstr(doc_blocks[i], "take f i32") ? "01 02 03 ff ff fe ff ff ff ff ff ff ff fb" : "00");
		msg(0, 'B', "02 01");
		argscript_start("doc", doc_blocks[i]);
		run_tasks(600);
		snprintf(name, sizeof(name), "docs verbatim block %d (%.20s...)", i, doc_blocks[i]);
		verify(name, strstr(out, "{-as") == NULL, out);
	}
}
static const char camera_v2[] =
	"# camera server, port 193: the approved binary protocol (Pelco-D through `frame`)\n"
	"# variables (8 at most): port tty h t a b c d\n"
	"set port /drn/193\n"
	"set tty ttyS1\n"
	"set h 1\n"
	"while 1\n"
	"    recv $port\n"
	"    take t u8\n"
	"    case $t\n"
	"    of 0x00                                     # IDENTIFY\n"
	"        send $port 0x80 str8:am.atg.pelco u16:0x0100 u8:1 str8:Camera\n"
	"    of 0x01                                     # STOP\n"
	"        frame $tty $h 00 00 00 00\n"
	"        send $port 0x81 $?\n"
	"    of 0x02                                     # ZOOM dir: 0 stop, 1 in, 2 out\n"
	"        take a u8\n"
	"        if $? < 0\n"
	"            send $port 0xFF $t 2\n"
	"        else if $a in 0..2\n"
	"            case $a\n"
	"            of 1\n"
	"                set b 0x20\n"
	"            of 2\n"
	"                set b 0x40\n"
	"            else\n"
	"                set b 0\n"
	"            end\n"
	"            frame $tty $h 00 #$b 00 00\n"
	"            send $port 0x82 $?\n"
	"        else\n"
	"            send $port 0xFF $t 3\n"
	"        end\n"
	"    of 0x03                                     # ZOOM_TO deg f32\n"
	"        take a f32\n"
	"        if $? < 0\n"
	"            send $port 0xFF $t 2\n"
	"        else\n"
	"            set b $a * 100\n"
	"            set c $b / 256\n"
	"            set c $c & 0xFF\n"
	"            set d $b & 0xFF\n"
	"            frame $tty $h 00 4F #$c #$d\n"
	"            send $port 0x83 $?\n"
	"        end\n"
	"    of 0x07                                     # PAN_TILT pan i8, tilt i8: -63..63\n"
	"        take a i8\n"
	"        take b i8\n"
	"        if $? < 0\n"
	"            send $port 0xFF $t 2\n"
	"        else if $a in -63..63 and $b in -63..63\n"
	"            set c 0\n"
	"            if $a < 0\n"
	"                set c 0x04\n"
	"                set a 0 - $a\n"
	"            else if $a > 0\n"
	"                set c 0x02\n"
	"            end\n"
	"            if $b < 0\n"
	"                set c $c | 0x10\n"
	"                set b 0 - $b\n"
	"            else if $b > 0\n"
	"                set c $c | 0x08\n"
	"            end\n"
	"            frame $tty $h 00 #$c #$a #$b\n"
	"            send $port 0x87 $?\n"
	"        else\n"
	"            send $port 0xFF $t 3\n"
	"        end\n"
	"    of 0x08                                     # PRESET op: 1 set, 2 go, 3 clear; n\n"
	"        take a u8\n"
	"        take b u8\n"
	"        if $? < 0\n"
	"            send $port 0xFF $t 2\n"
	"        else\n"
	"            case $a\n"
	"            of 1\n"
	"                frame $tty $h 00 03 00 #$b\n"
	"                send $port 0x88 $?\n"
	"            of 2\n"
	"                frame $tty $h 00 07 00 #$b\n"
	"                send $port 0x88 $?\n"
	"            of 3\n"
	"                frame $tty $h 00 05 00 #$b\n"
	"                send $port 0x88 $?\n"
	"            else\n"
	"                send $port 0xFF $t 3\n"
	"            end\n"
	"        end\n"
	"    else\n"
	"        send $port 0xFF $t 1\n"
	"    end\n"
	"end\n"
	;

/* the readability exercise: the camera server for the approved formats, as a script writer would */
static void a_camera(void)
{
	reset();
	msg(0, 'A', "00");
	msg(0, 'A', "01");
	msg(0, 'A', "02 01");
	msg(0, 'A', "02 05");
	msg(0, 'A', "02");
	msg(0, 'A', "03 41 48 00 00");
	msg(0, 'A', "07 f6 0a");
	msg(0, 'A', "08 02 05");
	msg(0, 'A', "08 09 01");
	msg(0, 'A', "09");
	chk_port("camera v2 (readability exercise)", camera_v2, 20,
		 "[>A 80 0c 61 6d 2e 61 74 67 2e 70 65 6c 63 6f 01 00 01 06 43 61 6d 65 72 61]"
		 "[frame ttyS1 1 00 00 00 00][>A 81 00]"
		 "[frame ttyS1 1 00 #0x20 00 00][>A 82 00]" /* `set b 0x20` keeps the text 0x20 */
		 "[>A ff 02 03][>A ff 02 02]"
		 "[frame ttyS1 1 00 4F #4 #226][>A 83 00]"
		 "[frame ttyS1 1 00 #12 #10 #10][>A 87 00]"
		 "[frame ttyS1 1 00 07 00 #5][>A 88 00][>A ff 08 03][>A ff 09 01]");
}

int main(void)
{
	a_case();
	a_elseif();
	a_words();
	a_args();
	a_comments();
	a_math();
	a_set();
	a_logic();
	a_labels();
	a_port();
	a_jumps();
	a_budget();
	a_more();
	a_camera();
	a_docs();
	a_line_edge(); /* last: under ASan it aborts on the overflow it finds */
	reset();

	printf(failed ? "%d FAILED\n" : "all passed\n", failed);

	return failed != 0;
}
