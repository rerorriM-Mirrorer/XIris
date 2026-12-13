# XIris on Linux

XIris runs on Linux through Proton, from XIris 1.0.15. This page assumes FFXI already runs on your Linux PC through
Proton or Wine, with Ashita or Windower.

**Tested so far:** Ubuntu with an NVIDIA RTX 5080 Laptop GPU, and Fedora with an AMD Radeon RX 9060 XT, both with Ashita
and GE-Proton 11. A player has confirmed Windower 4 on Pop!_OS with an NVIDIA card, also with GE-Proton 11
([#8](https://github.com/KraturLabs/XIris/issues/8)).

## Checklist

1. **A graphics driver with Vulkan.** NVIDIA's own driver for an NVIDIA card, Mesa for an AMD card. Ray tracing and path
   tracing need a card that has ray tracing, as on Windows.
2. **GE-Proton 11 or newer for the game.** XIris needs Wine 10.20 or newer, with DXVK and vkd3d-proton for Direct3D 12.
   GE-Proton 11 has all three and sets them up by itself.
3. **Install XIris as on Windows.** Follow [Installation](../README.md#installation): `d3d8.dll` and
   the `xiris` folder go beside your game loader, and the settings add-on goes in Ashita's or Windower's `addons` folder.
4. **Check the DLL settings.** XIris needs `d3d8`, `d3d12`, `d3d12core` and `dxgi` set to "native" (or "native, then
   builtin"). Proton sets all four by itself, so there is nothing to do. If your setup starts the game with Wine directly
   instead of Proton, set them in `winecfg`'s Libraries tab, or with `WINEDLLOVERRIDES="d3d8,d3d12,d3d12core,dxgi=n,b"`,
   and make sure DXVK and vkd3d-proton are installed in that Wine prefix.
5. **NVIDIA only: DLSS.** DLSS needs NVIDIA's `nvngx.dll` and `_nvngx.dll` in the prefix's `drive_c/windows/system32`
   folder. Proton copies them there by itself from the NVIDIA driver's `nvidia/wine` folder
   (`/usr/lib/x86_64-linux-gnu/nvidia/wine` on Ubuntu). If DLSS stays greyed out in XIris's settings panel, copy the two
   files there yourself.
6. **Check that it works.** Start the game as usual and log in with XIris's lighting on. `xiris.log`, beside `d3d8.dll`,
   names the XIris version near the top and should show `look helper ready`. If it shows `look helper stopped` instead,
   [open an issue](https://github.com/KraturLabs/XIris/issues) and attach `xiris.log` and `xiris-helper.log` (beside
   it).
