# LiteRT C API headers (v2.4.1)

Unmodified C headers from <https://github.com/google-ai-edge/LiteRT> tag `v2.4.1`
(`litert/c/...`), Apache-2.0 (see `LICENSE`). `build_config.h` is generated from
`litert/build_common/build_config.h.in` with GPU and NPU enabled, as in the prebuilt libraries.

They describe the C API of `libLiteRt.so` from the Maven AAR
`com.google.ai.edge.litert:litert:2.4.1`; the GPU accelerator `libLiteRtClGlAccelerator.so` comes
from `com.google.ai.edge.litert:litert-gpu:2.4.1`. The scanner does not link against them:
`common/ml/litert_runtime.cc` opens them with `dlopen` only when AI depth runs, so a phone with the
option off never loads them.
