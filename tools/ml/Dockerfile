# Conversion environment for the AI-depth models (PyTorch -> LiteRT .tflite).
# Google's converter (litert-torch) needs Linux or macOS, so on Windows it runs here.
#
#   docker build -t scanner-ml tools/ml
#   docker run --rm -v "%CD%\tools\ml:/work" -v "<out dir>:/out" -v "<hf cache>:/root/.cache/huggingface" scanner-ml \
#       python /work/convert.py --model da2s --height 518 --width 294 --out /out
#
# See tools/ml/README.md for the exact commands, versions and licences.
FROM python:3.12-slim

RUN apt-get update && apt-get install -y --no-install-recommends git ca-certificates libgl1 libglib2.0-0 \
    && rm -rf /var/lib/apt/lists/*

# CPU-only PyTorch (litert-torch 0.10.0 needs torch < 2.15)
RUN pip install --no-cache-dir torch==2.14.0 torchvision==0.29.0 --index-url https://download.pytorch.org/whl/cpu
RUN pip install --no-cache-dir litert-torch==0.10.0 jax==0.12.0 jaxlib==0.12.0 huggingface_hub safetensors pillow einops omegaconf addict \
    opencv-python-headless imageio "transformers<5"

# Upstream model code (all Apache-2.0), pinned to the commits that were converted.
RUN git clone https://github.com/DepthAnything/Depth-Anything-V2 /src/Depth-Anything-V2 \
    && git -C /src/Depth-Anything-V2 checkout a561b849ebae \
    && git clone https://github.com/DepthAnything/PromptDA /src/PromptDA \
    && git -C /src/PromptDA checkout 9161547ca715 \
    && git clone https://github.com/ByteDance-Seed/Depth-Anything-3 /src/Depth-Anything-3 \
    && git -C /src/Depth-Anything-3 checkout 3d835ec1a580

WORKDIR /work
