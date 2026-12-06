const bwrPalette = [
  [0, 0, 0, 255],
  [255, 255, 255, 255],
  [255, 0, 0, 255]
];

const bwPalette = [
  [0, 0, 0, 255],
  [255, 255, 255, 255]
];

function dithering(ctx, width, height, threshold, type) {
  const bayerThresholdMap = [
    [  15, 135,  45, 165 ],
    [ 195,  75, 225, 105 ],
    [  60, 180,  30, 150 ],
    [ 240, 120, 210,  90 ]
  ];

  const lumR = [];
  const lumG = [];
  const lumB = [];
  for (let i = 0; i < 256; i++) {
    lumR[i] = i * 0.299;
    lumG[i] = i * 0.587;
    lumB[i] = i * 0.114;
  }

  const imageData = ctx.getImageData(0, 0, width, height);
  const data = imageData.data;
  const imageDataLength = data.length;

  for (let i = 0; i < imageDataLength; i += 4) {
    data[i] = Math.floor(lumR[data[i]] + lumG[data[i + 1]] + lumB[data[i + 2]]);
  }

  const w = imageData.width;
  let newPixel, err;

  for (let currentPixel = 0; currentPixel < imageDataLength; currentPixel += 4) {
    if (type === "none") {
      data[currentPixel] = data[currentPixel] < threshold ? 0 : 255;
    } else if (type === "bayer") {
      const x = (currentPixel / 4) % w;
      const y = Math.floor((currentPixel / 4) / w);
      const map = Math.floor((data[currentPixel] + bayerThresholdMap[x % 4][y % 4]) / 2);
      data[currentPixel] = map < threshold ? 0 : 255;
    } else if (type === "floydsteinberg") {
      newPixel = data[currentPixel] < threshold ? 0 : 255;
      err = Math.floor((data[currentPixel] - newPixel) / 16);
      data[currentPixel] = newPixel;

      if (currentPixel + 4 < imageDataLength) data[currentPixel + 4] += err * 7;
      if (currentPixel + 4 * w - 4 < imageDataLength) data[currentPixel + 4 * w - 4] += err * 3;
      if (currentPixel + 4 * w < imageDataLength) data[currentPixel + 4 * w] += err * 5;
      if (currentPixel + 4 * w + 4 < imageDataLength) data[currentPixel + 4 * w + 4] += err * 1;
    } else {
      newPixel = data[currentPixel] < threshold ? 0 : 255;
      err = Math.floor((data[currentPixel] - newPixel) / 8);
      data[currentPixel] = newPixel;

      if (currentPixel + 4 < imageDataLength) data[currentPixel + 4] += err;
      if (currentPixel + 8 < imageDataLength) data[currentPixel + 8] += err;
      if (currentPixel + 4 * w - 4 < imageDataLength) data[currentPixel + 4 * w - 4] += err;
      if (currentPixel + 4 * w < imageDataLength) data[currentPixel + 4 * w] += err;
      if (currentPixel + 4 * w + 4 < imageDataLength) data[currentPixel + 4 * w + 4] += err;
      if (currentPixel + 8 * w < imageDataLength) data[currentPixel + 8 * w] += err;
    }

    data[currentPixel + 1] = data[currentPixel + 2] = data[currentPixel];
    data[currentPixel + 3] = 255;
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
  const [r1, g1, b1] = rgba1;
  const [r2, g2, b2] = rgba2;
  const rm = (r1 + r2) / 2;
  const r = r1 - r2;
  const g = g1 - g2;
  const b = b1 - b2;
  return Math.sqrt((2 + rm / 256) * r * r + 4 * g * g + (2 + (255 - rm) / 256) * b * b);
}

function getNearColor(pixel, palette) {
  let minDistance = 255 * 255 * 10;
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
  let minDistanceSquared = 255 * 255 * 3 + 1;
  let bestIndex = 0;
  for (let i = 0; i < palette.length; i++) {
    const rdiff = color[0] - palette[i][0];
    const gdiff = color[1] - palette[i][1];
    const bdiff = color[2] - palette[i][2];
    const distanceSquared = rdiff * rdiff + gdiff * gdiff + bdiff * bdiff;
    if (distanceSquared < minDistanceSquared) {
      minDistanceSquared = distanceSquared;
      bestIndex = i;
    }
  }
  return palette[bestIndex];
}

function updatePixel(imageData, index, color) {
  imageData[index] = color[0];
  imageData[index + 1] = color[1];
  imageData[index + 2] = color[2];
  imageData[index + 3] = color[3];
}

function getColorErr(color1, color2, rate) {
  return [
    Math.floor((color1[0] - color2[0]) / rate),
    Math.floor((color1[1] - color2[1]) / rate),
    Math.floor((color1[2] - color2[2]) / rate)
  ];
}

function updatePixelErr(imageData, index, err, rate, maxLen) {
  if (index + 2 >= maxLen) return;
  imageData[index] += err[0] * rate;
  imageData[index + 1] += err[1] * rate;
  imageData[index + 2] += err[2] * rate;
}

function ditheringCanvasByPalette(canvas, palette, type) {
  palette = palette || bwrPalette;

  const ctx = canvas.getContext('2d');
  const imageData = ctx.getImageData(0, 0, canvas.width, canvas.height);
  const w = imageData.width;
  const maxLen = imageData.data.length;

  // Use signed work buffer so accumulated error doesn't overflow Uint8ClampedArray prematurely
  const work = new Int16Array(maxLen);
  for (let i = 0; i < maxLen; i++) work[i] = imageData.data[i];

  for (let currentPixel = 0; currentPixel < maxLen; currentPixel += 4) {
    const cur = [
      Math.max(0, Math.min(255, work[currentPixel])),
      Math.max(0, Math.min(255, work[currentPixel + 1])),
      Math.max(0, Math.min(255, work[currentPixel + 2])),
      255
    ];
    const newColor = getNearColorV2(cur, palette);

    if (type === "bwr_floydsteinberg") {
      const err = getColorErr(cur, newColor, 16);
      updatePixel(imageData.data, currentPixel, newColor);
      updatePixelErr(work, currentPixel + 4, err, 7, maxLen);
      updatePixelErr(work, currentPixel + 4 * w - 4, err, 3, maxLen);
      updatePixelErr(work, currentPixel + 4 * w, err, 5, maxLen);
      updatePixelErr(work, currentPixel + 4 * w + 4, err, 1, maxLen);
    } else {
      const err = getColorErr(cur, newColor, 8);
      updatePixel(imageData.data, currentPixel, newColor);
      updatePixelErr(work, currentPixel + 4, err, 1, maxLen);
      updatePixelErr(work, currentPixel + 8, err, 1, maxLen);
      updatePixelErr(work, currentPixel + 4 * w - 4, err, 1, maxLen);
      updatePixelErr(work, currentPixel + 4 * w, err, 1, maxLen);
      updatePixelErr(work, currentPixel + 4 * w + 4, err, 1, maxLen);
      updatePixelErr(work, currentPixel + 8 * w, err, 1, maxLen);
    }
  }
  ctx.putImageData(imageData, 0, 0);
}