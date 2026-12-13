# the photo's face on her albedo: warped to her proportions, evened light,
# feathered into the old skin, and the rest of her skin brought to its tone
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter
F = sys.argv[1]
PHOTO = sys.argv[2]
Image.MAX_IMAGE_PIXELS = None
orig = np.asarray(Image.open(F + "/albedo_orig.jpg").convert("RGB"), dtype=np.float32)
T = np.load(F + "/texels.npz")
photo = Image.open(PHOTO).convert("RGB")
P = np.asarray(photo, dtype=np.float32)
H, W = P.shape[:2]
# (model picture, photo): read off the gridded pictures
PAIRS = [
    ((359.3, 532.7), (369.3, 535)), ((336, 531.7), (337, 539)), ((390, 542.7), (397, 542)),
    ((500, 536), (501.7, 536)), ((466.7, 542.7), (468, 542)), ((538, 536.7), (533, 540)),
    ((318, 511.7), (323, 516)), ((348, 488), (352, 501)), ((397, 505), (402, 515)),
    ((458, 506), (453, 515)), ((515, 488), (503, 501)), ((547, 498), (548, 515)),
    ((427, 610), (430, 610)), ((393, 622), (403, 620)), ((462, 622), (460, 620)), ((427, 537), (433, 537)),
    ((366, 682), (383, 663)), ((483, 683), (484, 663)), ((426, 669), (433, 655)),
    ((426, 682), (433, 667)), ((427, 701), (433, 687)), ((430, 765), (434, 740)),
    ((428, 400), (433, 410)), ((305, 540), (312, 547)), ((552, 540), (558, 547)),
    ((320, 680), (328, 660)), ((540, 675), (543, 660)), ((375, 745), (370, 723)), ((485, 745), (500, 723)),
    ((320, 450), (332, 463)), ((537, 450), (540, 463)),
    ((180, 260), (184, 272)), ((690, 260), (694, 272)), ((180, 900), (184, 880)), ((690, 900), (694, 880)),
]
src = np.array([a for a, b in PAIRS], float)
dst = np.array([b for a, b in PAIRS], float)
def U(r2):
    return np.where(r2 > 1e-9, r2 * np.log(r2 + 1e-12), 0.0)
n = len(src)
K = U(((src[:, None] - src[None]) ** 2).sum(-1)) + np.eye(n) * 40.0
A = np.hstack([np.ones((n, 1)), src])
L = np.block([[K, A], [A.T, np.zeros((3, 3))]])
coef = np.linalg.solve(L, np.vstack([dst, np.zeros((3, 2))]))
def warp(pts):
    out = np.zeros((len(pts), 2))
    for s in range(0, len(pts), 200000):
        q = pts[s:s + 200000]
        k = U(((q[:, None] - src[None]) ** 2).sum(-1))
        out[s:s + 200000] = k @ coef[:n] + np.hstack([np.ones((len(q), 1)), q]) @ coef[n:]
    return out
err = np.linalg.norm(warp(src) - dst, axis=1)
print("warp: landmark error median %.1f px, max %.1f px" % (np.median(err), err.max()))
# where the photo may be used: her face without the hair
face = [(362, 418), (433, 397), (503, 418), (543, 463), (556, 520), (556, 575), (548, 625), (534, 678),
        (505, 722), (470, 743), (434, 749), (398, 743), (366, 722), (334, 676), (320, 620), (313, 570),
        (315, 515), (328, 460)]
mask = Image.new("L", (W, H), 0)
ImageDraw.Draw(mask).polygon(face, fill=255)
mask = np.asarray(mask.filter(ImageFilter.GaussianBlur(11)), np.float32) / 255.0
# the photo's sun is in it: even out the two sides of the face
lum = P @ np.array([0.299, 0.587, 0.114], np.float32)
hard = (mask > 0.6).astype(np.float32)
def blur(a, r):
    k = np.exp(-0.5 * (np.arange(-3 * r, 3 * r + 1) / r) ** 2); k /= k.sum()
    for axis_ in (0, 1):
        pad = [(0, 0), (0, 0)]; pad[axis_] = (3 * r, 3 * r)
        e = np.pad(a.astype(np.float64), pad, mode="edge")
        n = e.shape[axis_]
        f = np.fft.rfft(e, n + len(k), axis=axis_) 
        g = np.fft.rfft(k, n + len(k))
        c = np.fft.irfft(f * (g[:, None] if axis_ == 0 else g[None, :]), n + len(k), axis=axis_)
        take = [slice(None), slice(None)]; take[axis_] = slice(6 * r, 6 * r + a.shape[axis_])
        a = c[tuple(take)]
    return a.astype(np.float32)
low = blur(lum * hard, 26) / np.maximum(blur(hard, 26), 1e-3)
axis = 433.0
xs = np.clip((2 * axis - np.arange(W)).round().astype(int), 0, W - 1)
sym = 0.5 * (low + low[:, xs])
gain = np.where(blur(hard, 26) > 0.02, sym / np.maximum(low, 1.0), 1.0)
P = np.clip(P * np.clip(1.0 + 0.85 * (gain - 1.0), 0.6, 1.7)[..., None], 0, 255)
def sample(img, q):
    x = np.clip(q[:, 0], 0, img.shape[1] - 1.001); y = np.clip(q[:, 1], 0, img.shape[0] - 1.001)
    x0, y0 = x.astype(int), y.astype(int); fx, fy = x - x0, y - y0
    if img.ndim == 3:
        fx, fy = fx[:, None], fy[:, None]
    return ((img[y0, x0] * (1 - fx) + img[y0, x0 + 1] * fx) * (1 - fy)
            + (img[y0 + 1, x0] * (1 - fx) + img[y0 + 1, x0 + 1] * fx) * fy)
# a smooth, larger copy of the photo keeps the sampling from showing its pixels
big = np.asarray(Image.fromarray(P.astype(np.uint8)).resize((W * 4, H * 4), Image.LANCZOS)
                 .filter(ImageFilter.UnsharpMask(radius=3, percent=20, threshold=3)), np.float32)
x, y = T["x"], T["y"]
ok = (x >= 0) & (y >= 0) & (x < orig.shape[1]) & (y < orig.shape[0])
x, y = x[ok], y[ok]
uvp = np.stack([T["u"][ok], T["v"][ok]], 1)
facing = T["facing"][ok]
q = warp(uvp)
col = sample(big, q * 4)
f = np.clip((facing - 0.18) / (0.62 - 0.18), 0, 1)
w = sample(mask, q) * f * f * (3 - 2 * f)
old = orig[y, x]
# brightness: the albedo keeps her own, the photo gives colour and detail
cheek = (w > 0.9) & (((q[:, 0] - 362) ** 2 + (q[:, 1] - 600) ** 2 < 900) | ((q[:, 0] - 505) ** 2 + (q[:, 1] - 600) ** 2 < 900))
old_skin, new_skin = np.median(old[cheek], 0), np.median(col[cheek], 0)
lum3 = np.array([0.299, 0.587, 0.114])
scale = (old_skin @ lum3) / max(new_skin @ lum3, 1.0)
scale = 1.0 + 0.6 * (scale - 1.0)
col = np.clip(col * scale, 0, 255)
# the engine's warm sun turns the lips' red loud: mute it where they are
lips = np.clip(1.4 - np.hypot((q[:, 0] - 433.0) / 52.0, (q[:, 1] - 671.0) / 18.0), 0.0, 1.0)[:, None]
grey = (col @ lum3)[:, None]
col = col + lips * 0.30 * (grey - col)
new_skin = new_skin * scale
print("skin before", old_skin.round(), "after", new_skin.round())
# the rest of her skin takes the same tone (warm, fairly light texels)
r, g, b = orig[..., 0], orig[..., 1], orig[..., 2]
skin = ((r > 95) & (r - b > 28) & (r - g > 14) & (r - g < 75) & (g > 60)).astype(np.uint8) * 255
skin = np.asarray(Image.fromarray(skin).filter(ImageFilter.GaussianBlur(2)), np.float32) / 255.0
ratio = np.clip(new_skin / np.maximum(old_skin, 1.0), 0.75, 1.25)
out = orig * (1.0 + skin[..., None] * (ratio - 1.0))
del skin
base = out[y, x]
acc = np.zeros(orig.shape[:2], np.float32); add = np.zeros(orig.shape, np.float32)
np.add.at(acc, (y, x), 1.0)
np.add.at(add, (y, x), base * (1 - w[:, None]) + col * w[:, None])
hit = acc > 0
out[hit] = add[hit] / acc[hit][:, None]
# the engine's low sun adds warmth of its own: take a little out of the skin
r, g, b = out[..., 0], out[..., 1], out[..., 2]
sk = ((r > 95) & (r - b > 22) & (r - g > 12) & (r - g < 80) & (g > 55))
lum_ = 0.299 * r + 0.587 * g + 0.114 * b
for k in range(3):
    c = out[..., k]
    c[sk] = lum_[sk] + 0.84 * (c[sk] - lum_[sk])
del sk, lum_
# bleed a few texels over the island edges, or the seams show at a distance
filled = Image.fromarray(np.clip(out, 0, 255).astype(np.uint8))
m = Image.fromarray((hit * 255).astype(np.uint8))
grown = filled
for _ in range(3):
    g2 = grown.filter(ImageFilter.MaxFilter(3))
    edge = np.asarray(m.filter(ImageFilter.MaxFilter(3))) > np.asarray(m)
    arr = np.asarray(grown).copy(); arr[edge] = np.asarray(g2)[edge]
    grown = Image.fromarray(arr); m = m.filter(ImageFilter.MaxFilter(3))
grown.save(F + "/albedo_photo.jpg", quality=93)
print("wrote", F + "/albedo_photo.jpg")
