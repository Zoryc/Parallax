# delaunay-triangulation (MIT, modified)

Origin: https://github.com/Bl4ckb0ne/delaunay-triangulation by Simon Zeni, from the
**MIT-licensed** period of that project (May 2018 to May 2019). Licence: `LICENSE` in
this folder (MIT, text from upstream commit `dc01cd0`, 2018-05-09).

**Do not update this code from upstream.** Upstream switched to GPLv3 on 2020-10-01
(commit `738b40d`); GPLv3 code cannot be shipped in this Apache-2.0 app.

## Provenance check (2026-12-06)

The five headers were compared token by token (comments, whitespace, `namespace dln`
and `inline` ignored) with every upstream commit:

| Upstream code | Similarity |
|---|---|
| 2018-05-08 `9837c28` ... 2019-05-24 `f426d09` (templated, MIT) | 0.976 to 0.979 |
| 2020-04-14 `5c45c0e` and later, incl. the GPLv3 commit `738b40d` | 0.29 to 0.30 |

So the bundled copy is the templated 2018/2019 MIT code. The 2020 rewrite that later
became GPLv3 (namespace `dt`, different structure) is not in this repository.

## Local changes (by the 3DLiveScanner author)

- Everything is wrapped in `namespace dln` and reformatted.
- `Vector2` carries an extra `glm::vec3 p` (the 3D point a 2D vertex came from), used by
  `common/tango/retango.cc`.
- Free functions in headers are marked `inline`.
