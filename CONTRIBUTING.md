# Contributing to XIris

Thank you for wanting to help.

## Reporting a fault or an idea

Use the forms under [Issues](https://github.com/KraturLabs/XIris/issues/new/choose). A fault report needs `xiris.log`
from beside `d3d8.dll`: it is how the cause gets found. Questions and pictures go to
[Discussions](https://github.com/KraturLabs/XIris/discussions).

## Sending a change

1. **Say what you plan first**, in an issue, before a larger change or a new feature. It saves you work if the idea
   does not fit, or is already under way.
2. **Build and test** as [Building from source](docs/BUILDING.md) describes. `scripts\Test.ps1` must pass; GitHub runs
   it on every pull request too.
3. **Something that can be seen** comes with a picture before and after, of the same spot at the same time of day.
4. **Say what you tested, what you did not, and what you could not** (a graphics card or system you do not have).
   The pull request template has the headings.
5. One change per pull request. Write "For #N" for the issue it belongs to.

## Code that is not yours

XIris is under the [GNU General Public License, version 3 or later](LICENSE), and your contribution is too. Code taken
from another project must have a licence that fits it, keeps its copyright notice, and gets a row in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). No game files, and nothing taken from the game's own programs.

## What to expect

XIris is a small project. A change may be merged as it is, reworked, or declined with the reason.
Pull requests are read in full before they are built, so a small one is looked at sooner.
