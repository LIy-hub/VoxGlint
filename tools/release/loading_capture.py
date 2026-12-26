"""Identify a native VoxGlint loading frame with its technology credit line."""

from functools import lru_cache
import io
import math
import time
from zipfile import ZipFile

from PIL import Image, ImageChops, ImageStat


GUI = "assets/minecraft_ue_bridge/textures/gui/"
MINIMUM_SCORE = 0.55


def rounded(value):
    return math.floor(value + 0.5)


def loading_regions(width, height):
    # Mirrors the wordmark and text placement in VoxGlintLoadingScreen.
    content = min(3 * width // 4, height)
    word_width = rounded(content * 3584 / 3100)
    word_height = rounded(word_width * 512 / 3584)
    word_half = (word_height + 1) // 2
    bar_y = min(rounded(height * 0.8325) - 5, height - 54)
    credits_y = bar_y - 24
    word_y = min(rounded(height * 0.48), credits_y - word_half - 8)
    return (
        ((width - word_width) // 2, rounded(word_y - word_height / 2), word_width, word_height),
        (10, credits_y - 1, width - 20, 11),
    )


def scaled_box(region, x_scale, y_scale):
    x, y, width, height = region
    return (rounded(x * x_scale), rounded(y * y_scale), rounded((x + width) * x_scale),
            rounded((y + height) * y_scale))


def screenshot_background(frame):
    width, height = frame.size
    corners = ((8, 8), (width - 9, 8), (8, height - 9), (width - 9, height - 9))
    # Desktop colour conversion can change the game's dark blue substantially.
    # Sample the flat background instead of assuming the pre-composition RGB.
    colors = [frame.getpixel(point) for point in corners]
    for candidate in colors:
        if max(candidate) <= 96 and sum(max(abs(value - base) for value, base in zip(color, candidate)) <= 5
                                        for color in colors) >= 3:
            return candidate
    return None


class LoadingScreenMatcher:
    def __init__(self, jar):
        with ZipFile(jar) as archive, Image.open(io.BytesIO(archive.read(GUI + "voxglint_wordmark.png"))) as image:
            self.wordmark = image.convert("RGBA")

    @lru_cache(maxsize=4)
    def references(self, width, height, background):
        possible_gui_scales = range(1, max(1, min(width // 320, height // 240)) + 1)
        groups = []
        for scale in possible_gui_scales:
            gui_width, gui_height = math.ceil(width / scale), math.ceil(height / scale)
            x_scale, y_scale = width / gui_width, height / gui_height
            wordmark, credits = loading_regions(gui_width, gui_height)
            word_box = scaled_box(wordmark, x_scale, y_scale)
            credits_box = scaled_box(credits, x_scale, y_scale)
            size = (word_box[2] - word_box[0], word_box[3] - word_box[1])
            rgba = self.wordmark.resize(size, Image.Resampling.BILINEAR)
            expected = Image.new("RGB", size, background)
            expected.paste(rgba, (0, 0), rgba)
            comparison_size = (min(120, size[0]), min(60, size[1]))
            base = Image.new("RGB", comparison_size, background).convert("L")
            feature = self.contrast(expected, base, comparison_size)
            groups.append((scale, word_box, credits_box, feature, base, comparison_size))
        return groups

    @staticmethod
    def contrast(image, background, size):
        return ImageChops.difference(image.convert("L").resize(size, Image.Resampling.BOX), background)

    def match(self, frame):
        if frame.width < 360 or frame.height < 240:
            return None
        frame = frame.convert("RGB")
        background = screenshot_background(frame)
        if background is None:
            return None
        for scale, word_box, credits_box, feature, base, size in self.references(*frame.size, background):
            observed = self.contrast(frame.crop(word_box), base, size)
            intersection = ImageStat.Stat(ImageChops.darker(feature, observed)).sum[0]
            union = ImageStat.Stat(ImageChops.lighter(feature, observed)).sum[0]
            score = intersection / union if union else 0
            credits = frame.crop(credits_box).convert("L")
            mask = credits.point(lambda value: 255 if value > 100 else 0)
            ink = mask.getbbox()
            # At a wrong GUI scale the progress bar can occupy this strip.
            # A line of text has multiple separated glyphs, unlike a solid bar.
            columns, _ = mask.getprojection()
            runs = sum(right and not left for left, right in zip(columns, columns[1:]))
            if score >= MINIMUM_SCORE and ink and ink[2] - ink[0] >= 75 * scale and runs >= 6:
                return {"guiScale": scale, "wordmarkScore": round(score, 3), "creditTextBounds": list(credits_box)}
        return None


class LoadingCapture:
    def __init__(self, matcher, path):
        self.matcher = matcher
        self.path = path
        self.samples = 0
        self.foreground_seen = False
        self.next_sample = 0
        self.proof = None
        self.capture_error = None

    def poll(self, windows, pid):
        now = time.monotonic()
        if self.matcher is None or self.proof or now < self.next_sample:
            return
        self.next_sample = now + 0.12
        foreground = windows.api.GetForegroundWindow()
        if not foreground or foreground not in {window for window, _ in windows.visible(pid)}:
            return
        self.foreground_seen = True
        try:
            frame = windows.client_frame(foreground)
            if frame is None:
                return
            self.samples += 1
            proof = self.matcher.match(frame)
            if proof:
                frame.save(self.path)
                self.proof = {"status": "verified", "file": self.path.name, "clientSize": list(frame.size), **proof}
        except OSError as error:
            self.capture_error = str(error)

    def result(self):
        if self.proof:
            return {**self.proof, "samples": self.samples}
        if self.matcher is None:
            status = "release-wordmark-unavailable"
        elif not self.foreground_seen:
            status = "minecraft-not-foreground"
        elif not self.samples and self.capture_error:
            status = "desktop-capture-unavailable"
        else:
            status = "verified-loading-frame-not-observed"
        return {"status": status, "samples": self.samples, "captureError": self.capture_error}
