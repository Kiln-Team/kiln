"""Which sentence the setup says when a program holds the launcher's file (hooks.nsh, CheckIfAppIsRunning); never executes
an .exe. Run with python -I launcher/src-tauri/nsis/test_file_in_use.py.

The macros run here in a small model of NSIS: Windows' Restart Manager is answered from a list of names. Whether those
calls are right for Windows itself is not checked by this.
"""
from pathlib import Path
import re
import unittest

HERE = Path(__file__).resolve().parent
PRODUCT = "Kiln Launcher"
# Tauri's sentences, as its English.nsh has them
SENTENCES = {"$(appRunning)": "{{product_name}} is running!", "$(appRunningOkKill)": "{{product_name}} is running! OK?",
             "$(failedToKillApp)": "Failed to kill {{product_name}}."}
SIZE = 668  # RM_PROCESS_INFO


class Ended(Exception):
    """Abort: the setup stops with these words."""


def words(line):
    line = re.sub(r"\s;.*$", "", line)
    return [w[1:-1] if w[0] in "\"'`" else w for w in re.findall(r"\"[^\"]*\"|'[^']*'|`[^`]*`|\S+", line)]


class Setup:
    """holders: what the Restart Manager names; ok: the player's answer; ends: whether RmShutdown can end them."""

    def __init__(self, holders, ok=True, ends=True, silent=False, passive=False):
        text = (HERE / "hooks.nsh").read_text()
        self.macros = {n: (p.split(), b.splitlines()) for n, p, b in re.findall(r"^!macro (\S+)([^\n]*)\n(.*?)^!macroend", text, re.M | re.S)}
        self.holders, self.ok, self.ends, self.silent = holders, ok, ends, silent
        self.v = {"$PassiveMode": "1" if passive else "0"}
        self.stack, self.asked, self.ended, self.open = [], [], False, False

    def value(self, text):
        return re.sub(r"\$(?:PassiveMode|R[0-9]|[0-9])", lambda m: self.v.get(m[0], ""), text.replace("$\\n", "\n"))

    def run(self, macro, *args):
        params, lines = self.macros[macro]
        given = {"${" + p + "}": a for p, a in zip(params, args)} | {"${RmForceShutdown}": "1"}
        lines = [re.sub(r"\$\{\w+\}", lambda m: given.get(m[0], m[0]), x.strip()) for x in lines]
        self.block([x for x in lines if x and not x.startswith(";")])

    def test(self, a):
        if a[0] == "${Silent}":
            return self.silent
        if a[0] == "${Cmd}":  # MessageBox MB_OKCANCEL $R2 IDCANCEL
            assert words(a[1])[0] == "MessageBox" and words(a[1])[3] == "IDCANCEL", a
            self.asked.append(self.v["$R2"])
            return not self.ok
        x, op, y = self.value(a[0]), a[1], self.value(a[2])
        return {"==": x.casefold() == y.casefold(), "!=": x.casefold() != y.casefold(), "=": x == y, "<>": x != y}[op]

    def block(self, lines):
        i = 0
        stack = []  # [this branch runs, a branch ran]
        while i < len(lines):
            op, *a = words(lines[i])
            live = all(s[0] for s in stack)
            if op in ("${If}", "${IfNot}"):
                hit = live and self.test(a) != (op == "${IfNot}")
                stack.append([hit, hit, live])
            elif op in ("${AndIf}", "${OrIf}"):
                s = stack[-1]
                if s[2] and s[0] == (op == "${AndIf}"):
                    s[0] = s[1] = self.test(a)
            elif op == "${ElseIf}":
                s = stack[-1]
                s[0] = s[2] and not s[1] and self.test(a)
                s[1] |= s[0]
            elif op == "${Else}":
                s = stack[-1]
                s[0] = s[2] and not s[1]
            elif op == "${EndIf}":
                stack.pop()
            elif op == "${For}":
                end = lines.index("${Next}", i)
                if live:
                    for n in range(int(a[1]), int(self.value(a[2])) + 1):
                        self.v[a[0]] = str(n)
                        self.block(lines[i + 1:end])
                i = end
            elif live:
                self.step(op, a)
            i += 1
        assert not stack

    def step(self, op, a):
        if op == "StrCpy":
            self.v[a[0]] = self.value(a[1])
        elif op == "IntOp":
            x, y = int(self.value(a[1])), int(self.value(a[3]))
            self.v[a[0]] = str({"-": x - y, "+": x + y, "*": x * y}[a[2]])
        elif op == "Pop":
            self.v[a[0]] = self.stack.pop()
        elif op == "nsis_tauri_utils::StrReplace":
            self.stack.append(SENTENCES[a[0]].replace(a[1], a[2]))
        elif op == "System::Alloc":
            self.room = int(a[0]) // SIZE
            self.stack.append("1000")
        elif op == "!insertmacro" and a[0] == "RestartManager_StartSession":
            self.v[a[1]], self.open = "7", True
        elif op == "!insertmacro" and a[0] == "RestartManager_RegisterFile":
            self.v["$0"] = "0"
        elif op == "!insertmacro" and a[0] == "RestartManager_EndSession":
            self.open = False
        elif op == "!insertmacro":
            self.run(a[0], *a[1:])
        elif op.casefold() == "system::call" and "RmGetList" in a[0]:
            room = self.room if "p R5" in a[0] else 0
            self.v["$0"] = "0" if len(self.holders) <= room else "234"
            self.v["$2"] = str(min(len(self.holders), room))
        elif op.casefold() == "system::call" and "RmShutdown" in a[0]:
            self.ended = self.ends
            self.v["$0"] = "0" if self.ends else "351"
        elif op.casefold() == "system::call" and a[0].startswith("*$R7("):
            self.v["$R8"] = self.holders[(int(self.v["$R7"]) - 1000) // SIZE]
        elif op.casefold() in ("system::call", "system::free", "filewrite"):
            pass
        elif op == "Abort":
            raise Ended(self.value(a[0]) if a else "")
        else:
            raise AssertionError(f"unsupported instruction: {op} {a}")

    def check(self):
        try:
            self.run("CheckIfAppIsRunning", r"C:\Kiln\kiln-launcher.exe", PRODUCT)
            return None
        except Ended as e:
            return str(e)
        finally:
            assert not self.open, "the Restart Manager's session stays open"


class FileInUse(unittest.TestCase):
    def test_nobody_holds_it(self):
        s = Setup([])
        self.assertIsNone(s.check())
        self.assertEqual((s.asked, s.ended), ([], False))

    def test_the_launcher_or_no_name_keeps_the_old_sentences(self):
        for holders in ([PRODUCT], [""], [PRODUCT, PRODUCT], ["x"] * 9):  # (nine: more than there is room for)
            with self.subTest(holders=holders):
                s = Setup(holders)
                self.assertIsNone(s.check())
                self.assertEqual((s.asked, s.ended), (["Kiln Launcher is running! OK?"], True))
                self.assertEqual(Setup(holders, ok=False).check(), "Kiln Launcher is running!")
                self.assertEqual(Setup(holders, ends=False).check(), "Failed to kill Kiln Launcher.")

    def test_another_program_is_named(self):
        for holders, names in ((["Some Editor"], "Some Editor"), ([PRODUCT, "Some Editor", "", "A Backup"], "Some Editor, A Backup")):
            with self.subTest(holders=holders):
                s = Setup(holders)
                self.assertIsNone(s.check())
                self.assertTrue(s.ended)
                no, stays = Setup(holders, ok=False), Setup(holders, ends=False)
                for said in (s.asked[0], no.check(), stays.check()):
                    self.assertIn(f"Kiln Launcher's file is in use by: {names}.", said)
                self.assertIn("OK to close it now. Anything not saved in it may be lost.", s.asked[0])
                self.assertFalse(no.ended)

    def test_an_update_by_the_launcher_asks_nothing(self):
        for how in ({"silent": True}, {"passive": True}):
            with self.subTest(how=how):
                s = Setup(["Some Editor"], **how)
                self.assertIsNone(s.check())
                self.assertEqual((s.asked, s.ended), ([], True))
        self.assertIn("Some Editor", Setup(["Some Editor"], ends=False, passive=True).check())


if __name__ == "__main__":
    unittest.main()
