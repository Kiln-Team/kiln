# SPDX-License-Identifier: MIT
"""What leave-lab said of its moves (REPORT) and of what is there (TALLY)."""
import time

from lab import seen
from lab.play import NotDone


def leaves_in_a_save(lab, who, by):
    """The player logs out by the mod's hand, right after a world save was accepted; `by` stays and gives the order."""
    bot = who.bot
    lab.do("command", by, line=f"leavelab out {who.name}", mod="leave-lab", within_s=30)
    end = time.monotonic() + 60
    while (info := lab.call(bot.info))["phase"] not in ("Left", "Failed", "Free"):
        if time.monotonic() > end:
            raise NotDone(f"player {who.name} did not leave: {info['phase']}")
        lab.turn(0.1)
    who._bot, who.here = None, False  # as the verb leave does
    return dict(phase=info["phase"], reason=info.get("reason", ""))


def same(record, before, after):
    """Whether each item is there as often in all as before, wherever it lies now."""
    j = seen.Facts()
    for item, was in before["items"].items():
        now = after["items"][item]
        j.fact(f"{item}: {was['all']} -> {now['all']} (backpack {now['backpack']}, storage {now['storage']}, chest {now['chest']})", was["all"] == now["all"])
    return j


def nothing_after(record, report, at_once):
    """Whether no item moved in the steps after the one that saw the player leaving; at_once: in that step neither."""
    j = seen.Facts()
    for way, w in report["ways"].items():
        j.fact(f"{way}: {w['at']} in the step of the leave, {w['after']} after it, answers {w['answers_after']}",
               w["after"] == 0 and (not at_once or w["at"] == 0) if report["left"] else None)
    return j


def answered(record, report):
    """Whether each queued move got one answer."""
    j = seen.Facts()
    for way, w in report["ways"].items():
        j.fact(f"{report['player']}, {way}: {w['answered']} answers to {w['queued']} moves", w["answered"] == w["queued"] > 0)
    return j


def only_done(record, report):
    """Whether each move of a player who stayed went through."""
    j = seen.Facts()
    for way, w in report["ways"].items():
        j.fact(f"{report['player']}, {way}: {w['before']}", list(w["before"]) == ["Done"] and not w["answers_after"] and report["left"] == 0)
    return j


def busy(record, report):
    """Whether items moved along each way in the ten steps before the leave."""
    j = seen.Facts()
    for way, w in report["ways"].items():
        j.fact(f"{way}: {w['last_ten']} in the last ten steps, {w['before']} before", True if w["last_ten"] >= 5 else None)
    return j
