# i18n/game

Empty here on purpose. The main project keeps its translations of the game's own texts into nine languages in this folder
(`base/<lang>.tsv`), which only its PC setup reads. This Android port does not use them, and as translations of Nintendo's
texts they are not repeated here: see [mkw-recomp](https://github.com/adriadam10/mkw-recomp/tree/main/i18n/game).

When merging the main project, leave them out: `git rm -r --ignore-unmatch i18n/game/base i18n/game/1.8.0 i18n/game/1.9.0`.
