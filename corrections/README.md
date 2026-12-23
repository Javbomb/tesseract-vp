# Meter corrections

A correction file tells a colorimeter (such as an i1Display Pro) what your display's light looks like, so it can read the colours more accurately. Both files here are spectral (`.ccss`), so they work with any colorimeter that takes spectral corrections.

| Display | File | Where it comes from |
|---|---|---|
| XGIMI Titan Noir Max | [XGIMI Titan Noir Max - Qalif.ccss](<XGIMI Titan Noir Max - Qalif.ccss>) | measured with a Qalif spectrometer |
| XGIMI Aura 3 Max | [XGIMI Aura 3 Max - JETI 1501.ccss](<XGIMI Aura 3 Max - JETI 1501.ccss>) | FS Home Theater, digitised from a JETI 1501 measurement |

## Add one to your Cube

1. Open the file above on your computer, phone or tablet and press **Download raw file** (the arrow at the top right of the file).
2. Open the Cube's page in the browser: `http://<your Cube's address>:8090`.
3. Go to **Display Calibration**, then **Meter corrections**, press **Add correction files** and choose the file.
4. The file is now in the list. On the Cube's own screen, open **Display Calibration**, **Saved**, **Meter corrections**, choose it and press **Use this one**.

If an iPhone or iPad greys the file out, rename it so that it ends in `.txt`.

## Yours isn't here?

- On the Cube's own screen, Meter corrections can also search the DisplayCAL database.
- With a spectrometer you can make one on the Cube: **Make a correction**.
- If you have a good file for your display and would like to share it, please post it in the [AVS Forum thread](https://www.avsforum.com/threads/3357959/), with the display and the meter it was made with.

If one of these files is yours and you would like it changed or taken down, please [open an issue](https://github.com/Javbomb/tesseract-vp/issues).
