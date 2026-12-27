# android/app

| File | What |
|---|---|
| `GameActivity.java` | SDL's activity with the runtime's library names; a library in the app's private files wins over the packaged one |
| `AndroidManifest.xml` | The app: landscape, a large heap, no extraction of the libraries |
| `mkw.ini` | The settings file the runtime reads, as tested on an RG557. `pad_layout = xbox`: Android names a button by its label, so the one marked A is the game's A wherever it is |
| `args.txt` | `MKW_*` settings read at each start (`runtime/platform/linux_android.c`) |
