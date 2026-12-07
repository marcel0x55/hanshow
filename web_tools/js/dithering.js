const bwrPalette = [
  [0, 0, 0, 255],
  [255, 255, 255, 255],
  [255, 0, 0, 255]
];

const bwPalette = [
  [0, 0, 0, 255],
  [255, 255, 255, 255]
];

// Physical BWR 2.13" SSD1680 optical reflectance values used internally during error diffusion
// so luminance errors & color distance match real e-paper ink while canvas output stays crisp #000/#FFF/#F00.
const OPTICAL_BLACK = [18, 18, 18];
const OPTICAL_WHITE = [244, 244, 240];
const OPTICAL_RED   = [206, 36, 32];

function clamp255(v) {
  return v < 0 ? 0 : (v > 255 ? 255 : v);
}

function clampErr(v, lim = 128) {
  return v < -lim ? -lim : (v > lim ? lim : v);
}

function addLumaErr(buf, w, h, x, y, delta) {
  if (x < 0 || x >= w || y < 0 || y >= h) return;
  buf[y * w + x] += delta;
}

function dithering(ctx, width, height, threshold, type) {
  const bayerThresholdMap = [
    [  15, 135,  45, 165 ],
    [ 195,  75, 225, 105 ],
    [  60, 180,  30, 150 ],
    [ 240, 120, 210,  90 ]
  ];

  const imageData = ctx.getImageData(0, 0, width, height);
  const data = imageData.data;
  const count = width * height;
  const luma = new Float32Array(count);

  for (let i = 0, p = 0; i < count; i++, p += 4) {
    luma[i] = 0.299 * data[p] + 0.587 * data[p + 1] + 0.114 * data[p + 2];
  }

  for (let y = 0; y < height; y++) {
    const serpentine = (type === "floydsteinberg" || type === "Atkinson" || type === "stucki") && ((y & 1) === 1);
    const xStart = serpentine ? width - 1 : 0;
    const xEnd = serpentine ? -1 : width;
    const step = serpentine ? -1 : 1;

    for (let x = xStart; x !== xEnd; x += step) {
      const idx = y * width + x;
      const oldVal = clamp255(luma[idx]);
      let outVal;

      if (type === "none") {
        outVal = oldVal < threshold ? 0 : 255;
      } else if (type === "bayer") {
        // Symmetric zero-centered ordered dither preserving full tonal span
        const bayerOffset = (bayerThresholdMap[x & 3][y & 3] - 127.5) * 0.85;
        outVal = (oldVal + bayerOffset) < threshold ? 0 : 255;
      } else {
        outVal = oldVal < threshold ? 0 : 255;
        const err = oldVal - outVal;
        const dir = step;

        if (type === "stucki") {
          const e = err / 42;
          addLumaErr(luma, width, height, x + dir,     y,     e * 8);
          addLumaErr(luma, width, height, x + 2 * dir, y,     e * 4);
          addLumaErr(luma, width, height, x - 2 * dir, y + 1, e * 2);
          addLumaErr(luma, width, height, x - dir,     y + 1, e * 4);
          addLumaErr(luma, width, height, x,           y + 1, e * 8);
          addLumaErr(luma, width, height, x + dir,     y + 1, e * 4);
          addLumaErr(luma, width, height, x + 2 * dir, y + 1, e * 2);
          addLumaErr(luma, width, height, x - 2 * dir, y + 2, e * 1);
          addLumaErr(luma, width, height, x - dir,     y + 2, e * 2);
          addLumaErr(luma, width, height, x,           y + 2, e * 4);
          addLumaErr(luma, width, height, x + dir,     y + 2, e * 2);
          addLumaErr(luma, width, height, x + 2 * dir, y + 2, e * 1);
        } else if (type === "Atkinson") {
          const e = err / 8;
          addLumaErr(luma, width, height, x + dir,     y,     e);
          addLumaErr(luma, width, height, x + 2 * dir, y,     e);
          addLumaErr(luma, width, height, x - dir,     y + 1, e);
          addLumaErr(luma, width, height, x,           y + 1, e);
          addLumaErr(luma, width, height, x + dir,     y + 1, e);
          addLumaErr(luma, width, height, x,           y + 2, e);
        } else {
          // Serpentine Floyd-Steinberg (default smooth B&W photo dithering)
          const e = err / 16;
          addLumaErr(luma, width, height, x + dir, y,     e * 7);
          addLumaErr(luma, width, height, x - dir, y + 1, e * 3);
          addLumaErr(luma, width, height, x,       y + 1, e * 5);
          addLumaErr(luma, width, height, x + dir, y + 1, e * 1);
        }
      }

      const p = idx * 4;
      data[p] = outVal;
      data[p + 1] = outVal;
      data[p + 2] = outVal;
      data[p + 3] = 255;
    }
  }

  ctx.putImageData(imageData, 0, 0);
}

function canvas2bytes(canvas, type = 'bw') {
  const ctx = canvas.getContext("2d");
  const imageData = ctx.getImageData(0, 0, canvas.width, canvas.height);
  const data = imageData.data;

  const arr = [];
  let buffer = [];

  for (let x = canvas.width - 1; x >= 0; x--) {
    for (let y = 0; y < canvas.height; y++) {
      const index = (canvas.width * 4 * y) + x * 4;
      const r = data[index];
      const g = data[index + 1];
      const b = data[index + 2];
      const isRed = (r > 127 && g < 100 && b < 100);
      const isWhite = (r > 127 && g > 127 && b > 127);

      if (type !== 'bwr') {
        // Keep BW pixel white (1) under red pigment so red renders cleanly without black muddiness
        buffer.push((isWhite || isRed) ? 1 : 0);
      } else {
        buffer.push(isRed ? 1 : 0);
      }

      if (buffer.length === 8) {
        arr.push(parseInt(buffer.join(''), 2));
        buffer = [];
      }
    }
  }
  return arr;
}

function getColorDistance(rgba1, rgba2) {
  const r1 = rgba1[0], g1 = rgba1[1], b1 = rgba1[2];
  const r2 = rgba2[0], g2 = rgba2[1], b2 = rgba2[2];
  const rm = (r1 + r2) * 0.5;
  const r = r1 - r2;
  const g = g1 - g2;
  const b = b1 - b2;
  return Math.sqrt((2 + rm / 256) * r * r + 4 * g * g + (2 + (255 - rm) / 256) * b * b);
}

function getNearColor(pixel, palette) {
  let minDistance = Infinity;
  let paletteIndex = 0;

  for (let i = 0; i < palette.length; i++) {
    const distance = getColorDistance(pixel, palette[i]);
    if (distance < minDistance) {
      minDistance = distance;
      paletteIndex = i;
    }
  }
  return palette[paletteIndex];
}

function getNearColorV2(color, palette) {
  return getNearColor(color, palette);
}

function addRgbErr(work, w, h, x, y, er, eg, eb, weight) {
  if (x < 0 || x >= w || y < 0 || y >= h) return;
  const off = (y * w + x) * 3;
  work[off]     += er * weight;
  work[off + 1] += eg * weight;
  work[off + 2] += eb * weight;
}

function pickBestBwrIndex(curRgb, origR, origG, origB, palette, allowRed, redBias01) {
  // Compare against optical paper ink tones so dark reds & warm highlights map naturally
  const opticalEntries = [
    OPTICAL_BLACK,
    OPTICAL_WHITE,
    OPTICAL_RED
  ];

  // Check distance to Black (index 0) and White (index 1) first
  let bestIdx = 0;
  let bestDist = Infinity;

  const limit = allowRed ? Math.min(palette.length, 3) : Math.min(palette.length, 2);
  for (let i = 0; i < limit; i++) {
    const ref = opticalEntries[i] || palette[i];
    let d = getColorDistance(curRgb, ref);
    if (i === 2) {
      // Gentle perceptual boost or penalty based on user Red Accent preference (0..1, 0.45 = balanced)
      const scale = 1.18 - redBias01 * 0.36; // 0 -> 1.18 (stricter), 0.5 -> 1.00, 1.0 -> 0.82 (eager)
      d *= scale;
    }
    if (d < bestDist) {
      bestDist = d;
      bestIdx = i;
    }
  }

  // Secondary check using original pixel redness to prevent brown/skin/gray areas from turning noisy red
  if (bestIdx === 2 && !allowRed) {
    bestIdx = 0;
  }
  void origR; void origG; void origB;
  return bestIdx;
}

function isPixelReddish(r, g, b, redBias01) {
  // Measure how strongly the pixel favors true red over green & blue (rejects skin, beige, orange-brown, and warm gray)
  const maxGB = g > b ? g : b;
  const redExcess = r - maxGB;
  if (redExcess <= 0 || r < 56) return false;
  const sat = redExcess / r;
  const minExcess = 52 - redBias01 * 36; // 0 -> 52, 0.45 -> ~35.8, 1.0 -> 16
  const minSat = 0.32 - redBias01 * 0.18; // 0 -> 0.32, 0.45 -> ~0.239, 1.0 -> 0.14
  if (redExcess < minExcess || sat < minSat) return false;
  // Guard against yellow/orange/skin-brown hues where green sits significantly above blue
  const yellowShift = g - b;
  if (yellowShift > 0) {
    const hueRatio = 2.1 - redBias01 * 1.25; // 0.45 -> ~1.54 (blocks >~23 deg orange/brown)
    if ((r - g) < yellowShift * hueRatio) return false;
  }
  return true;
}

function ditheringCanvasByPalette(canvas, palette, type, options) {
  palette = palette || bwrPalette;
  const opts = options || {};
  const redBias = (typeof opts.redBias === 'number') ? Math.max(0, Math.min(100, opts.redBias)) / 100 : 0.45;

  const ctx = canvas.getContext('2d');
  const imageData = ctx.getImageData(0, 0, canvas.width, canvas.height);
  const w = imageData.width;
  const h = imageData.height;
  const pix = imageData.data;
  const count = w * h;

  // Store original RGB for Smart Red Gate & copy into Float32Array error buffer
  const orig = new Uint8ClampedArray(count * 3);
  const work = new Float32Array(count * 3);
  for (let i = 0, p = 0, j = 0; i < count; i++, p += 4, j += 3) {
    orig[j]     = work[j]     = pix[p];
    orig[j + 1] = work[j + 1] = pix[p + 1];
    orig[j + 2] = work[j + 2] = pix[p + 2];
  }

  const isSmart = (type === "bwr_smart");
  const isAtkinson = (type === "bwr_Atkinson");
  // Damp chromatic residual outside the 3-color gamut while preserving 100% luminance accuracy
  const chromaDamp = isSmart ? 0.42 : (isAtkinson ? 0.55 : 0.65);

  const opticalPalette = [OPTICAL_BLACK, OPTICAL_WHITE, OPTICAL_RED];

  for (let y = 0; y < h; y++) {
    const serpentine = (y & 1) === 1;
    const xStart = serpentine ? w - 1 : 0;
    const xEnd = serpentine ? -1 : w;
    const dir = serpentine ? -1 : 1;

    for (let x = xStart; x !== xEnd; x += dir) {
      const idx = y * w + x;
      const j = idx * 3;
      const p = idx * 4;

      const cr = clamp255(work[j]);
      const cg = clamp255(work[j + 1]);
      const cb = clamp255(work[j + 2]);
      const curRgb = [cr, cg, cb];

      const origR = orig[j], origG = orig[j + 1], origB = orig[j + 2];
      const allowRed = !isSmart || isPixelReddish(origR, origG, origB, redBias);

      const bestIdx = pickBestBwrIndex(curRgb, orig[j], orig[j + 1], orig[j + 2], palette, allowRed, redBias);
      const outColor = palette[bestIdx];
      const optColor = opticalPalette[bestIdx] || outColor;

      // Write exact display palette RGB (#000000, #FFFFFF, #FF0000) to canvas
      pix[p]     = outColor[0];
      pix[p + 1] = outColor[1];
      pix[p + 2] = outColor[2];
      pix[p + 3] = 255;

      // Compute optical error relative to physical panel ink reflectance
      const rawEr = cr - optColor[0];
      const rawEg = cg - optColor[1];
      const rawEb = cb - optColor[2];

      // Preserve 100% of luminance error and dampen out-of-gamut chromatic error to avoid fake red speckles
      const eY = 0.299 * rawEr + 0.587 * rawEg + 0.114 * rawEb;
      const er = clampErr(eY + (rawEr - eY) * chromaDamp, 128);
      const eg = clampErr(eY + (rawEg - eY) * chromaDamp, 128);
      const eb = clampErr(eY + (rawEb - eY) * chromaDamp, 128);

      if (isAtkinson) {
        const w1 = 1 / 8;
        addRgbErr(work, w, h, x + dir,     y,     er, eg, eb, w1);
        addRgbErr(work, w, h, x + 2 * dir, y,     er, eg, eb, w1);
        addRgbErr(work, w, h, x - dir,     y + 1, er, eg, eb, w1);
        addRgbErr(work, w, h, x,           y + 1, er, eg, eb, w1);
        addRgbErr(work, w, h, x + dir,     y + 1, er, eg, eb, w1);
        addRgbErr(work, w, h, x,           y + 2, er, eg, eb, w1);
      } else {
        // Serpentine Floyd-Steinberg (used by bwr_smart and bwr_floydsteinberg)
        addRgbErr(work, w, h, x + dir, y,     er, eg, eb, 7 / 16);
        addRgbErr(work, w, h, x - dir, y + 1, er, eg, eb, 3 / 16);
        addRgbErr(work, w, h, x,       y + 1, er, eg, eb, 5 / 16);
        addRgbErr(work, w, h, x + dir, y + 1, er, eg, eb, 1 / 16);
      }
    }
  }

  ctx.putImageData(imageData, 0, 0);
}