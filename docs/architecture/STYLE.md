# How the architecture docs are written

These rules apply to every page in `docs/architecture/`.
The pages are for two readers: the maintainer, coming back after time away, and a new contributor who has never opened the code.

## Voice

**Explain it like the reader is 15.**
The reader is smart and curious but does not know the jargon, the history, or the code.
Every page should make sense to someone who plays Skyrim and has written a little code.

- **Short sentences, one idea each.**
  No parentheses inside parentheses, and no chains of semicolons.
  A sentence that needs a colon and two semicolons should be a list instead.
- **Plain words first.**
  Write "the list of things the player might need right now", then give it its name: the *need vector*.
  After that, the name is enough.
- **Concrete examples.**
  A paragraph about scoring is clearer with a running case: the player is at 20% health in a fight and carries two healing potions.
- **Impersonal.**
  No "you" and no "we".
  The subjects are the system, its parts, and "the player".
  Instructions use the imperative: "Add a row to needs.csv", not "you add a row".
- **Confident.**
  State how the system works.
  Avoid "currently", "normally", "approximately" unless the hedge is the point.
- **British spelling**, matching the code and the INI keys: armour, favourites, colour.

## Content

- **Present tense, current state only.**
  The page describes the system as it is in the latest release.
  It does not say what it used to do, what changed in which version, or what a roadmap phase planned.
- **History goes in footnotes.**
  When a detail only makes sense with its history, add a footnote, for example `[^0.24.43]`.
  Footnotes collect at the bottom of the page.
  The body must read correctly with every footnote deleted.
- **Why before how, ideas before code.**
  Each section says what a part does and why it exists, then names the class or file once.
- **No codenames in the body.**
  Write "the old learner's feature", not "D2"; "the effect catalog", not "R11"; "the live engine", not "engine B".
  The [glossary](GLOSSARY.md) lists every codename once, so old commits and logs stay readable.
- **Formulas get a plain reading.**
  Put the formula in a code block.
  Under it, one bullet per term saying what it means in everyday words.
  Then work one small example with numbers.
- **Known bugs are boxed.**
  A known defect goes in a `> **Known issue:**` box at the end of its section, linked to the [source audit](12-source-audit.md).
  It never goes inline in the explanation.

## Code references

- **At the end of a section, never mid-sentence.**
  A section ends with a **Where it lives** line or table.
- **File paths, no line numbers.**
  Line numbers go stale with every commit.
  Name the function or class instead: `CheckHashSkip` in `src/pipeline/PipelineCoordinator.cpp`.
- Link paths relative to the page, for example `../../src/UpdateLoop.cpp`.

## Diagrams

- **Diagrams are images,** committed as SVG in `docs/architecture/img/`.
- Each image is drawn in [D2](https://d2lang.com) from a source file in `docs/architecture/img/src/`, named after the page it belongs to: `0-update-tick.d2` belongs to `0-pipeline.md`.
  Edit the source, then run `python -I tools/docs/render_diagrams.py` to regenerate the image.
  Never edit an SVG by hand.
- Diagram labels follow the same voice as the text: plain words, no class names.
  The text under the diagram names the code.
- Every image has alt text that says what the diagram shows, so the page still reads without it.
- One diagram, one idea.
  A diagram that needs a legend with more than four entries should be two diagrams.

## Page shape

```markdown
# Title

One line: what this part of Huginn does.

## In short
Three to five sentences. A reader who stops here knows what the part is for,
what goes in and what comes out.

## How it works
One section per idea, each ending with "Where it lives".

## Settings
The INI keys that change this part, with their defaults. Omit if there are none.

## Known issues
Links to the source audit. Omit if there are none.

[^footnotes]
```

## Markdown source

- **One sentence per line.**
  The rendered page is unchanged, and a diff shows exactly which sentence changed.
- Headings in sentence case: "When the pipeline runs", not "When The Pipeline Runs".
- Tables only for things that really are tables: settings, file locations, comparisons.
  Explanations go in prose or lists.
