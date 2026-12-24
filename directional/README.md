# Local directional packs

`directional_pack.py` reads a Doom patch-sprite IWAD or PWAD and writes a new `.tfedir` with a `.provenance.json` sidecar. It uses the first RGB palette in PLAYPAL. If the patch WAD omits that lump, pass `--palette-wad` with the WAD containing its matching PLAYPAL. The converter handles transparent gaps, opaque palette index zero, tall patch posts and Doom's dual-rotation mirror names. It records SHA-256 values and can preserve the text of supplied credits in the sidecar. TFE remaps the supplemental RGB colors into the currently loaded level palette, so the pack works with the original indexed software and GPU paths.

Run with Python 3.11 or later. Keep the original WAD and the generated resources outside the Alpha ZIP.

```powershell
python -B TFE_Coop/tools/directional_pack.py --wad 'C:/your/local/authorized-sprites.wad' --mapping 'C:/your/local/mappings.json' --credits 'C:/your/local/credits.txt' --output 'C:/your/local/enemy-attacks.tfedir'
```

Each mapping entry names an original WAX, a zero-based native animation state and a zero-based native frame. Use the four-character Doom sprite prefix plus its frame letter in `sprite`. Rotation names such as `EXAMA2A8` provide the first angle directly and the second by mirroring it. All eight standard rotations map to 32 native viewing bins in groups of four. For packs with the opposite convention, set `reverse` to true. Optional `views` overrides can place additional variants into individual native bins. A value of null explicitly leaves that bin to the original WAX. Missing rotations also leave the original frame available. Rotation zero supplies the same image to every otherwise unavailable angle of its frame.

```json
{
  "schema": 1,
  "provenance": {
    "title": "My local test sprites",
    "creator": "Source art author",
    "license": "Applicable permission or license"
  },
  "entries": [
    {
      "actor": "STORMFIN.WAX",
      "state": 1,
      "frame": 0,
      "sprite": "EXAMA",
      "scale": 1.0,
      "shift_x": 0,
      "shift_y": 0,
      "views": {"27": "EXAMB2", "28": null}
    }
  ]
}
```

`scale` applies to the pixel dimensions and Doom anchor together. `shift_x` moves the result right and `shift_y` moves the result up, in output pixels. This lets authors align the art with the native sprite's visual origin. The engine uses the original world position and original WAX scale. Walking, pain and death remain original unless specifically mapped. The local appearance settings have no effect on the fixed native frame and state timing.

The [Xim candidate mapping](xim-candidates.json) carries 14 metadata-only entries for seven native attack states across six actor types. It reuses the prior audit and proposes visual scales and anchors for review. The supplied Xim notices do not establish sprite-specific authorizations. Obtain applicable permission before using the candidate mappings. On a locally authorized copy of the audited edition, select this mapping and add `--credits` separately for its `XIMSWD.txt` and `SWDOOM2.txt` so their text travels with the generated pack. Commandos, Dark Troopers, Boba Fett, other unmatched cases and 3D models retain their native visuals. [Phase 5 audit](../docs/ALPHA_DIRECTIONAL.md)
