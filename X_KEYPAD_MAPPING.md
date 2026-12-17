# X11 Keypad Mapping for different models

On all models, digits 0 to 9 are mapped as normal ASCII keysyms 0x30 to 0x39, and the D-pad keys are mapped as `Left`/`Up`/`Right`/`Down`.

Here are the special key mappings.

## Nokia 8110 4G (`nokia-argon`)

- `*`: `KP_Multiply`
- `#`: `KP_Divide`
- Soft Left: `Menu`
- Soft Right: `XF86Back`
- Soft Center: `Return`
- Call: `XF86Phone`
- End/Backspace: `BackSpace`
- Power: `XF86PowerOff`

## Nokia 2720 Flip (`nokia-beatles`)

- `*`: `KP_Multiply`
- `#`: `KP_Divide`
- Soft Left: `Menu`
- Soft Right: `XF86Back`
- Soft Center: `Return`
- Call: `XF86Phone`
- End / Power: `XF86PowerOff`
- Matrix Backspace (row 1, col 5): `BackSpace`
- Left-side button (`KEY_CAMERA`, row 0, col 5): `XF86WebCam`
- Volume Up (`gpio90`): `XF86AudioRaiseVolume`
- Volume Down (`pm8941_resin`): `XF86AudioLowerVolume`

## Nokia 800 Tough (`nokia-coconut`)

- `*`: `KP_Multiply`
- `#`: `KP_Divide`
- Soft Left: `Menu`
- Soft Right: `XF86Back`
- Soft Center: `Return`
- Call: `XF86Phone`
- Backspace / Clear (row 1, col 5): `BackSpace`
- End / Power (`gpio98` + `pm8941_pwrkey`): `XF86PowerOff`
- Camera / Assistant slot (`KEY_CAMERA`, row 0, col 5): `XF86WebCam`
- D-pad Down (`pm8941_resin`): `Down` (`KEY_DOWN`)
- D-pad Up (`matrix_keypad` row 3, col 3): `Up` (`KEY_UP`)

## Nokia 8000 4G (`nokia-sparkler`)

- `*` (`gpio90` `KEY_NUMERIC_STAR` and matrix row 0, col 4): `KP_Multiply`
- `#` (`pm8941_resin` `KEY_NUMERIC_POUND` and matrix row 2, col 4): `KP_Divide`
- Soft Left (`KEY_COMPOSE`, matrix row 1, col 0): `Menu`
- Soft Right (`KEY_BACK`, matrix row 3, col 1): `XF86Back`
- Soft Center (`KEY_ENTER`, matrix row 3, col 0): `Return`
- Call (`KEY_PICKUP_PHONE` `0x1bd`, matrix row 0, col 0): `XF86PickupPhone`
- Backspace / Clear (matrix row 1, col 5 and row 2, col 5): `BackSpace`
- End / Power (`pm8941_pwrkey`): `XF86PowerOff`
- Assistant / Camera slot (`KEY_CAMERA`, matrix row 0, col 5): `XF86WebCam`
- D-pad (`Left` / `Up` / `Right` / `Down`, matrix row 2 col 0 / row 3 col 3 / row 3 col 2 / row 3 col 4): `Left` / `Up` / `Right` / `Down`

