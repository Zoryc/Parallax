#!/usr/bin/env python3
"""Convert the AI-depth candidates (Apache-2.0 checkpoints only) to LiteRT .tflite files
that run fully on the LiteRT GPU accelerator. Runs inside the Docker image of tools/ml/Dockerfile.

    python /work/convert.py --model da2s  --height 518 --width 294 --out /out
    python /work/convert.py --model pdas  --height 518 --width 294 --out /out   # Prompt Depth Anything Small
    python /work/convert.py --model da3s  --height 518 --width 294 --out /out   # Depth Anything 3 Small
    python /work/convert.py --model da3b  --height 518 --width 294 --out /out   # Depth Anything 3 Base

Input sizes are portrait (H > W) because the scanner's texture frames are 1080 x 1920; both must be
multiples of 14 (the ViT patch size). Every file has one image input [1, 3, H, W] (RGB, divided by
255, then ImageNet mean/std, NCHW). Prompt Depth Anything has a second input [1, 1, PH, PW]: metric
depth normalised to 0..1 by its own min/max (the model's normalize() moved out of the graph);
its output is in the same 0..1 units (denormalise with the same min/max).

GPU-clean rewrites (the approach of litert-community/Depth-Anything-3-Small's convert_da3.py,
Apache-2.0, applied to all three model families):
  1. fused-QKV attention -> three Linears and 4-D attention (no 5-D reshape)           exact
  2. LayerScale gamma folded into attn.proj / mlp.fc2                                    exact
  3. positional embedding interpolated once for the fixed grid and stored as a constant exact
  4. ConvTranspose2d(k=s, stride=s) -> zero-stuffing + Conv2d                            exact (~1e-7)
  5. only with --no-align-corners: bilinear resize align_corners=True -> False         approximate
     (litert-community needed it on a Pixel 8a; LiteRT 2.4.1 on the S20 FE's Adreno 650 runs
     align_corners=True on the GPU, so by default the converted models are exact)
The script prints the correlation and mean relative difference between the original and the
rewritten PyTorch model on a test image, and the op check of the exported file.
"""
import argparse, collections, json, math, os, sys, time, types

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

MEAN = np.array([0.485, 0.456, 0.406], np.float32)
STD = np.array([0.229, 0.224, 0.225], np.float32)
BANNED = {'GATHER_ND', 'GATHER', 'TOPK_V2', 'PACK', 'SPLIT', 'FLEX_ERF', 'ERF', 'TRANSPOSE_CONV',
          'BROADCAST_TO'}


def test_image(h, w):
    from PIL import Image
    for p in ("/src/Depth-Anything-V2/assets/examples/demo01.jpg", "/work/test.jpg"):
        if os.path.exists(p):
            img = Image.open(p).convert("RGB").resize((w, h), Image.BICUBIC)
            a = (np.asarray(img, np.float32) / 255.0 - MEAN) / STD
            return torch.from_numpy(np.transpose(a, (2, 0, 1))[None].astype(np.float32))
    torch.manual_seed(0)
    return torch.randn(1, 3, h, w)


# ---------------------------------------------------------------------------------------------
# rewrites shared by the DINOv2 copies in Depth-Anything-V2 and PromptDA

def split_qkv(net, attention_cls):
    def fwd(self, x, *args, **kwargs):
        B, N, C = x.shape
        H = self.num_heads
        q = self.q_lin(x).reshape(B, N, H, C // H).permute(0, 2, 1, 3) * self.scale
        k = self.k_lin(x).reshape(B, N, H, C // H).permute(0, 2, 1, 3)
        v = self.v_lin(x).reshape(B, N, H, C // H).permute(0, 2, 1, 3)
        a = (q @ k.transpose(-2, -1)).softmax(-1)
        return self.proj((a @ v).transpose(1, 2).reshape(B, N, C))
    n = 0
    for mod in net.modules():
        if isinstance(mod, attention_cls):
            C = mod.qkv.in_features
            w, b = mod.qkv.weight, mod.qkv.bias
            for name, sl in (("q_lin", slice(0, C)), ("k_lin", slice(C, 2 * C)), ("v_lin", slice(2 * C, 3 * C))):
                lin = nn.Linear(C, C, bias=b is not None)
                with torch.no_grad():
                    lin.weight.copy_(w[sl])
                    if b is not None:
                        lin.bias.copy_(b[sl])
                setattr(mod, name, lin)
            mod.forward = types.MethodType(fwd, mod)
            n += 1
    print(f"split qkv in {n} attention blocks")


def bake_layerscale(net):
    n = 0
    for block in net.modules():
        if hasattr(block, "ls1") and hasattr(block.ls1, "gamma") and hasattr(block, "attn"):
            g = block.ls1.gamma.data.squeeze()
            with torch.no_grad():
                block.attn.proj.weight.mul_(g.unsqueeze(1))
                if block.attn.proj.bias is not None:
                    block.attn.proj.bias.mul_(g)
            block.ls1 = nn.Identity()
            n += 1
        if hasattr(block, "ls2") and hasattr(block.ls2, "gamma") and hasattr(block, "mlp"):
            g = block.ls2.gamma.data.squeeze()
            last = block.mlp.fc2 if hasattr(block.mlp, "fc2") else \
                [c for c in block.mlp.children() if isinstance(c, nn.Linear)][-1]
            with torch.no_grad():
                last.weight.mul_(g.unsqueeze(1))
                if last.bias is not None:
                    last.bias.mul_(g)
            block.ls2 = nn.Identity()
            n += 1
    print(f"folded {n} LayerScale into Linear")


def bake_pos_embed(net, h, w):
    """DINOv2 (DA-V2 / PromptDA copy): call the original interpolate_pos_encoding once."""
    n = 0
    for mod in net.modules():
        if hasattr(mod, "interpolate_pos_encoding") and hasattr(mod, "pos_embed"):
            gh, gw = h // 14, w // 14
            dummy = torch.zeros(1, gh * gw + 1, mod.pos_embed.shape[-1])
            with torch.no_grad():
                # DINOv2's prepare_tokens_with_masks unpacks "B, nc, w, h = x.shape" (so its "w" is the
                # image height) and calls interpolate_pos_encoding(x, w, h): same argument order here
                baked = mod.interpolate_pos_encoding(dummy, h, w).detach().clone()
            mod.register_buffer("_baked_pos", baked)
            mod.interpolate_pos_encoding = types.MethodType(lambda self, x, ww, hh: self._baked_pos, mod)
            n += 1
    print(f"baked {n} positional embeddings for a {h // 14} x {w // 14} grid")


class ZeroStuffConvT(nn.Module):
    """ConvTranspose2d(k=s, stride=s, padding 0) == zero-stuffed upsample + Conv2d(flipped)."""

    def __init__(self, ct, h, w):
        super().__init__()
        assert ct.kernel_size[0] == ct.stride[0] and ct.padding == (0, 0)
        self.s, self.k = ct.stride[0], ct.kernel_size[0]
        self.register_buffer("w", ct.weight.flip(2, 3).transpose(0, 1).contiguous())
        self.register_buffer("b", ct.bias.detach().clone() if ct.bias is not None else torch.zeros(ct.out_channels))
        mk = np.zeros((h * self.s, w * self.s), np.float32)
        mk[::self.s, ::self.s] = 1.0
        self.register_buffer("mask", torch.from_numpy(mk)[None, None])

    def forward(self, x):
        h, w = x.shape[-2], x.shape[-1]
        xn = F.interpolate(x, size=(h * self.s, w * self.s), mode="nearest")
        y = F.conv2d(xn * self.mask, self.w, bias=self.b, padding=self.k - 1)
        return y[:, :, :h * self.s, :w * self.s]


def swap_convtranspose(net, run):
    sizes, hooks = {}, []
    for name, mod in net.named_modules():
        if isinstance(mod, nn.ConvTranspose2d):
            hooks.append(mod.register_forward_hook(
                (lambda nm: lambda m, i, o: sizes.__setitem__(nm, i[0].shape[-2:]))(name)))
    with torch.no_grad():
        run()
    for hk in hooks:
        hk.remove()

    def swap(module, prefix=""):
        for name, ch in module.named_children():
            full = f"{prefix}.{name}" if prefix else name
            if isinstance(ch, nn.ConvTranspose2d):
                setattr(module, name, ZeroStuffConvT(ch, *sizes[full]))
            else:
                swap(ch, full)
    swap(net)
    print(f"replaced {len(sizes)} ConvTranspose2d")


def no_align_corners():
    """All bilinear resizes with align_corners=False (the only non-exact rewrite)."""
    orig = F.interpolate

    def interp(input, size=None, scale_factor=None, mode="nearest", align_corners=None, **kw):
        if mode in ("bilinear", "bicubic"):
            align_corners = False
        return orig(input, size=size, scale_factor=scale_factor, mode=mode, align_corners=align_corners, **kw)
    F.interpolate = interp
    nn.functional.interpolate = interp
    return orig


# ---------------------------------------------------------------------------------------------
# models

def build_da2s(h, w):
    sys.path.insert(0, "/src/Depth-Anything-V2")
    from huggingface_hub import hf_hub_download
    from depth_anything_v2.dpt import DepthAnythingV2
    from depth_anything_v2.dinov2_layers.attention import Attention
    net = DepthAnythingV2(encoder="vits", features=64, out_channels=[48, 96, 192, 384])
    ckpt = hf_hub_download("depth-anything/Depth-Anything-V2-Small", "depth_anything_v2_vits.pth")
    net.load_state_dict(torch.load(ckpt, map_location="cpu"))
    net.eval()

    class Wrap(nn.Module):
        def __init__(s, n):
            super().__init__()
            s.n = n

        def forward(s, x):
            return s.n(x)  # [1, H, W] relative inverse depth (ReLU)
    return Wrap(net).eval(), net, Attention, None, "disparity"


def build_pdas(h, w, ph, pw):
    sys.path.insert(0, "/src/PromptDA")
    from huggingface_hub import hf_hub_download
    from promptda.promptda import PromptDA
    import importlib
    ckpt = hf_hub_download("depth-anything/prompt-depth-anything-vits", "model.ckpt")
    net = PromptDA(encoder="vits", ckpt_path=ckpt).eval()
    attn_mod = importlib.import_module("dinov2.layers.attention") if "dinov2.layers.attention" in sys.modules \
        else None
    attention_cls = None
    for m in net.modules():
        if type(m).__name__ in ("Attention", "MemEffAttention"):
            attention_cls = type(m).__mro__[-3] if type(m).__name__ == "MemEffAttention" else type(m)
            break

    class Wrap(nn.Module):
        """image already normalised; prompt already in 0..1; output 0..1 (sigmoid)."""

        def __init__(s, n):
            super().__init__()
            s.n = n

        def forward(s, x, prompt):
            hh, ww = x.shape[-2:]
            feats = s.n.pretrained.get_intermediate_layers(x, s.n.model_config['layer_idxs'],
                                                           return_class_token=True)
            return s.n.depth_head(feats, hh // 14, ww // 14, prompt)
    prompt = torch.rand(1, 1, ph, pw)
    return Wrap(net).eval(), net, attention_cls, prompt, "metric_prompt"


def build_da3(h, w, variant, x, no_ac):
    """Depth Anything 3 (Small or Base) monocular head. Same rewrites as litert-community's convert_da3.py."""
    sys.path.insert(0, "/src/Depth-Anything-3/src")
    for _n, _t in (("bool", bool), ("float", float), ("int", int), ("object", object), ("str", str)):
        if not hasattr(np, _n):
            setattr(np, _n, _t)
    from huggingface_hub import hf_hub_download
    from safetensors.torch import load_file
    from depth_anything_3.cfg import create_object
    from depth_anything_3.model.dinov2.layers.attention import Attention
    import depth_anything_3.model.dinov2.layers.rope as rope
    import depth_anything_3.model.dinov2.vision_transformer as vt

    # RoPE: constant table size (torch.export cannot trace int(positions.max()))
    def rope_fwd(self, tokens, positions):
        fd = tokens.size(-1) // 2
        c, s = self._compute_frequency_components(fd, 128, tokens.device, tokens.dtype)
        v, hh = tokens.chunk(2, dim=-1)
        v = self._apply_1d_rope(v, positions[..., 0], c, s)
        hh = self._apply_1d_rope(hh, positions[..., 1], c, s)
        return torch.cat((v, hh), dim=-1)
    rope.RotaryPositionEmbedding2D.forward = rope_fwd

    repo = {"da3s": "depth-anything/DA3-SMALL", "da3b": "depth-anything/DA3-BASE"}[variant]
    cfg = json.load(open(hf_hub_download(repo, "config.json")))
    net = create_object(cfg["config"]).eval()
    sd = load_file(hf_hub_download(repo, "model.safetensors"))
    missing, unexpected = net.load_state_dict({(k[6:] if k.startswith("model.") else k): v for k, v in sd.items()},
                                              strict=False)
    print(f"DA3 load: {len(missing)} missing, {len(unexpected)} unexpected keys")

    class Mono(nn.Module):
        def __init__(s, n):
            super().__init__()
            s.b, s.h = n.backbone, n.head

        def forward(s, x):
            hh, ww = x.shape[-2], x.shape[-1]
            f, _ = s.b(x.unsqueeze(1), cam_token=None)
            return s.h(f, hh, ww, patch_start_idx=0)["depth"]
    ref = Mono(net).eval()(x).detach().clone()   # original model (only the exact RoPE change)

    # attention with separate q/k/v (DA3 has q/k norm and RoPE)
    def attn(self, x, pos=None, attn_mask=None):
        B, N, C = x.shape
        H = self.num_heads
        Hd = C // H
        q = self.q_lin(x).reshape(B, N, H, Hd).permute(0, 2, 1, 3)
        k = self.k_lin(x).reshape(B, N, H, Hd).permute(0, 2, 1, 3)
        v = self.v_lin(x).reshape(B, N, H, Hd).permute(0, 2, 1, 3)
        q, k = self.q_norm(q), self.k_norm(k)
        if self.rope is not None and pos is not None:
            q = self.rope(q, pos)
            k = self.rope(k, pos)
        a = ((q * self.scale) @ k.transpose(-2, -1)).softmax(-1)
        return self.proj_drop(self.proj((a @ v).transpose(1, 2).reshape(B, N, C)))
    Attention.forward = attn
    for mod in net.modules():
        if isinstance(mod, Attention):
            C = mod.qkv.in_features
            wq, bq = mod.qkv.weight, mod.qkv.bias
            for name, sl in (("q_lin", slice(0, C)), ("k_lin", slice(C, 2 * C)), ("v_lin", slice(2 * C, 3 * C))):
                lin = nn.Linear(C, C, bias=bq is not None)
                with torch.no_grad():
                    lin.weight.copy_(wq[sl])
                    if bq is not None:
                        lin.bias.copy_(bq[sl])
                setattr(mod, name, lin)

    # positional embedding: bicubic resize of the constant, done once
    gh, gw = h // 14, w // 14
    for mod in net.modules():
        if hasattr(mod, "interpolate_pos_encoding") and hasattr(mod, "pos_embed"):
            with torch.no_grad():
                N = mod.pos_embed.shape[1] - 1
                M = int(math.sqrt(N))
                dim = mod.pos_embed.shape[-1]
                pe = mod.pos_embed.float()
                patch = F.interpolate(pe[:, 1:].reshape(1, M, M, dim).permute(0, 3, 1, 2), size=(gh, gw),
                                      mode="bicubic", antialias=False).permute(0, 2, 3, 1).reshape(1, -1, dim)
                baked = torch.cat((pe[:, :1], patch), dim=1).to(mod.pos_embed.dtype)
            mod.register_buffer("_baked_pos", baked)
            mod.interpolate_pos_encoding = types.MethodType(lambda self, x, ww, hh: self._baked_pos, mod)

    # camera token: in-place index assignment -> torch.cat (SELECT_V2 otherwise)
    def gil(self, x, n=1, export_feat_layers=[], **kwargs):
        B, S, _, H, W = x.shape
        x = self.prepare_tokens_with_masks(x)
        output, aux_output = [], []
        total = len(self.blocks)
        take = range(total - n, total) if isinstance(n, int) else n
        pos, pos_nodiff = self._prepare_rope(B, S, H, W, x.device)
        local_x = x
        for i, blk in enumerate(self.blocks):
            if i < self.rope_start or self.rope is None:
                g_pos, l_pos = None, None
            else:
                g_pos, l_pos = pos_nodiff, pos
            if self.alt_start != -1 and i == self.alt_start:
                if kwargs.get("cam_token", None) is not None:
                    cam_token = kwargs.get("cam_token")
                else:
                    ref = self.camera_token[:, :1].expand(B, -1, -1)
                    src = self.camera_token[:, 1:].expand(B, S - 1, -1)
                    cam_token = torch.cat([ref, src], dim=1)
                x = torch.cat([cam_token.unsqueeze(2), x[:, :, 1:]], dim=2)
            if self.alt_start != -1 and i >= self.alt_start and i % 2 == 1:
                x = self.process_attention(x, blk, "global", pos=g_pos, attn_mask=kwargs.get("attn_mask", None))
            else:
                x = self.process_attention(x, blk, "local", pos=l_pos)
                local_x = x
            if i in take:
                out_x = torch.cat([local_x, x], dim=-1) if self.cat_token else x
                output.append((out_x[:, :, 0], out_x))
            if i in export_feat_layers:
                aux_output.append(x)
        return output, aux_output
    vt.DinoVisionTransformer._get_intermediate_layers_not_chunked = gil

    import depth_anything_3.model.utils.head_utils as hu
    import depth_anything_3.model.dualdpt as dd
    import depth_anything_3.model.dpt as dpt
    orig_ci = hu.custom_interpolate

    def ci(x, size=None, scale_factor=None, mode="bilinear", align_corners=True):
        return orig_ci(x, size=size, scale_factor=scale_factor, mode=mode, align_corners=False)
    if no_ac:
        hu.custom_interpolate = ci
        dd.custom_interpolate = ci
        dpt.custom_interpolate = ci
    # the head's UV sin-cos re-embedding broadcasts (BROADCAST_TO); its weight is 0.1, disabled
    for mod in net.modules():
        if isinstance(mod, dd.DualDPT) and getattr(mod, "pos_embed", False):
            mod.pos_embed = False
    return Mono(net).eval(), net, ref, None, "depth"


# ---------------------------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", required=True, choices=["da2s", "pdas", "da3s", "da3b"])
    ap.add_argument("--height", type=int, required=True)
    ap.add_argument("--width", type=int, required=True)
    ap.add_argument("--prompt-height", type=int, default=160)
    ap.add_argument("--prompt-width", type=int, default=90)
    ap.add_argument("--out", default="/out")
    ap.add_argument("--no-align-corners", action="store_true",
                    help="apply rewrite 5 (only for GPUs that reject align_corners=True; the S20 FE's "
                         "Adreno 650 with LiteRT 2.4.1 accepts it, so the default keeps the model exact)")
    a = ap.parse_args()
    h, w = a.height, a.width
    assert h % 14 == 0 and w % 14 == 0, "sizes must be multiples of 14"
    torch.set_grad_enabled(False)
    x = test_image(h, w)
    t0 = time.time()

    if a.model == "da3s" or a.model == "da3b":
        # DA3: the rewrites happen inside build_da3 except ConvTranspose and LayerScale
        wrap, net, ref, prompt, kind = build_da3(h, w, a.model, x, a.no_align_corners)
        bake_layerscale(net)
        swap_convtranspose(net, lambda: wrap(x))
        out = wrap(x)
        args = (x,)
        r, o = ref.flatten().numpy(), out.flatten().numpy()
        corr = np.corrcoef(r, o)[0, 1]
        rel = np.abs(r - o).mean() / (np.abs(r).mean() + 1e-9)
        print(f"FIDELITY original vs GPU-clean: corr {corr:.6f}, mean rel diff {rel * 100:.3f} %")
    else:
        if a.model == "da2s":
            wrap, net, attention_cls, prompt, kind = build_da2s(h, w)
            args = (x,)
        else:
            wrap, net, attention_cls, prompt, kind = build_pdas(h, w, a.prompt_height, a.prompt_width)
            args = (x, prompt)
        ref = wrap(*args).detach().clone()
        scale = float(ref.abs().max())

        def check(step):
            d = float((wrap(*args) - ref).abs().max())
            print(f"after {step}: max abs diff {d:.2e} (output max {scale:.2f})")
        split_qkv(net, attention_cls)
        check("split qkv")
        bake_layerscale(net)
        check("LayerScale")
        bake_pos_embed(net, h, w)
        check("pos_embed")
        swap_convtranspose(net, lambda: wrap(*args))
        check("ConvTranspose")
        if a.no_align_corners:
            no_align_corners()
        out = wrap(*args)
        r, o = ref.flatten().numpy(), out.flatten().numpy()
        corr = np.corrcoef(r, o)[0, 1]
        rel = np.abs(r - o).mean() / (np.abs(r).mean() + 1e-9)
        print(f"FIDELITY original vs GPU-clean: corr {corr:.6f}, mean rel diff {rel * 100:.3f} %")

    import litert_torch
    name = f"{a.model}_{h}x{w}" + (f"_p{a.prompt_height}x{a.prompt_width}" if a.model == "pdas" else "") +         ("_noac" if a.no_align_corners else "")
    path = os.path.join(a.out, name + "_fp32.tflite")
    os.makedirs(a.out, exist_ok=True)
    litert_torch.convert(wrap.eval(), args).export(path)

    from ai_edge_litert.interpreter import Interpreter
    it = Interpreter(model_path=path)
    it.allocate_tensors()
    ops = collections.Counter(d.get("op_name", "?") for d in it._get_ops_details())
    bad = {k: v for k, v in ops.items() if k in BANNED}
    over4 = sum(1 for d in it.get_tensor_details() if len(d.get("shape", [])) > 4)
    for i, d in enumerate(args):
        it.set_tensor(it.get_input_details()[i]["index"], d.numpy())
    it.invoke()
    tfl = it.get_tensor(it.get_output_details()[0]["index"]).flatten()
    corr_tfl = np.corrcoef(out.flatten().numpy(), tfl)[0, 1]
    info = {
        "file": os.path.basename(path), "model": a.model, "kind": kind, "height": h, "width": w,
        "inputs": [[int(v) for v in d["shape"]] for d in it.get_input_details()],
        "outputs": [[int(v) for v in d["shape"]] for d in it.get_output_details()],
        "bytes": os.path.getsize(path), "banned_ops": {k: int(v) for k, v in bad.items()}, "tensors_over_4d": over4,
        "corr_tflite_cpu_vs_torch": float(corr_tfl), "seconds": round(time.time() - t0, 1),
    }
    if ref is not None:
        info["corr_vs_original"] = float(corr)
        info["mean_rel_diff_vs_original"] = float(rel)
    print("RESULT " + json.dumps(info))
    json.dump(info, open(path[:-7] + ".json", "w"), indent=1)


if __name__ == "__main__":
    main()
