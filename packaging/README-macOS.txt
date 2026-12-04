SQRT sampler for macOS (instrument (Amiga sampler))
Runs on Intel and Apple Silicon Macs, macOS 10.13 or later.

INSTALLATION
1. Copy "SQRT sampler.component" to  ~/Library/Audio/Plug-Ins/Components   (Audio Unit: Logic, GarageBand, Live)
2. Copy "SQRT sampler.vst3"      to  ~/Library/Audio/Plug-Ins/VST3         (VST3: Live, Reaper, Bitwig, Cubase...)
3. "SQRT sampler.app" is the standalone version: put it wherever you like (e.g. Applications).
   (In Finder: Go > Go to Folder... and paste the path.)

4. IMPORTANT: the plugin is not signed by Apple, so macOS blocks it the first time.
   Open Terminal and paste these commands:

   xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/"SQRT sampler.component"
   xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/"SQRT sampler.vst3"
   xattr -dr com.apple.quarantine /Applications/"SQRT sampler.app"

   (the last one only if you put the app in Applications)

5. Restart your DAW (Logic/Live may need a new plugin scan).
