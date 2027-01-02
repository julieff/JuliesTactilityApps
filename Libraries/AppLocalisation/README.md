# AppLocalisation

Opens the translations of an app package (`translations/<locale>.po`) with Tactility's `localisation-module`.

In `main/CMakeLists.txt`, add `Source/AppLocalisation.c` to the sources, `Include` and the SDK's
`Modules/localisation-module/include` to the include directories and `localisation-module` to `REQUIRES`.

```cpp
#include <AppLocalisation.h>

AppL10nScope l10n("com.example.myapp"); // first in main(). C: app_l10n_open() and app_l10n_close()
lv_label_set_text(label, tr("Delete"));
```

`tt app translations` writes `translations/messages.pot`, the template for a new language.

Apache-2.0. Unmodified copy of `Libraries/AppLocalisation` of [TactilityApps](https://github.com/TactilityProject/TactilityApps), revision `107789aea36414751fde0521a230e6a7cc379d44`.
