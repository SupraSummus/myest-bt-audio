# myest-bt-audio: repository conventions

This repository holds a Bluetooth speaker built on rvuos.
rvuos lives in its own repository, at the commit `README.md` names,
and its own `CLAUDE.md` governs any change made there.
Read `DESIGN.md` before changing anything here.

## Language

Everything in this repository is written in English:
code, comments, documentation, commit messages.
Conversation with the maintainer may happen in Polish,
but nothing Polish lands in the repo.

## Prose style

All prose uses semantic line breaks, as [sembr.org](https://sembr.org/) specifies.
Each sentence starts on a new line.
Long sentences break at clause boundaries,
so that a diff touches only the clause that changed.
This applies to Markdown files, docstrings, and long comments.
Do not reflow paragraphs to a fixed column width.

## Sources

A fact about the hardware names where it comes from:
a datasheet with its section or table,
a reference manual with its chapter,
or a measurement on the board.
A fact not yet checked against a source is marked as unconfirmed.

## Documentation of decisions

Architectural decisions live in `DESIGN.md`.
When a decision changes,
edit `DESIGN.md` in the same commit as the code that implements the change.
Open questions are listed explicitly in `DESIGN.md`,
rather than left implicit in the code.
