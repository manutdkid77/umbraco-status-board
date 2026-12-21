# Nextion screen file: step by step

The D1 mini draws everything on the screen itself (rectangles and text), and the screen reports each touch as x, y. So the screen file only needs **one empty page and three fonts**. This is made once in Nextion Editor and loaded from a microSD card.

Screen: Nextion NX3224T028_011 (Basic, 2.8", 240 × 320, used sideways as 320 × 240). Made with Nextion Editor 1.68.2 (Windows only; it needs the Windows feature .NET Framework 3.5).

## 1. New project

1. Open Nextion Editor. Choose **File → New**, save the project as `statusboard.HMI` in `firmware\nextion\`.
2. In the **Setting** window, on **Device**, choose **Basic**, then **NX3224T028_011**.
3. On **Display**, choose direction **90** (the page becomes 320 wide, 240 high) and **Character encoding: iso-8859-1**. Click **OK**.

## 2. Fonts (three, in this order)

Open **Tools → Font Generator** three times. Each time: font **Arial**, encoding **iso-8859-1**, anti-aliasing on, range **All characters**, the height, Bold and name below. Click **Generate font**, save it in the `nextion` folder, and click **Yes** to add it to the project.

| Font ID | Height | Bold | Name |
|---|---|---|---|
| 0 | 16 | no | arial16 |
| 1 | 24 | no | arial24 |
| 2 | 48 | yes | arial48b |

The **Fonts** panel (bottom left) must show ID 0, 1, 2 in this order: the code picks fonts by number.

## 3. The page

Optional, for a tidy start-up colour: select the page and set **bco** to `6473` (dark navy) in the **Attribute** panel. You can also rename it `main` in the **Page** panel. The code does not depend on either. Add **no** components.

## 4. Make the screen file

1. Press **Ctrl + S** to save.
2. Click **Compile**. The **Output** panel must end with 0 errors.
3. Choose **File → TFT file output**, pick the `nextion` folder, click **Output**. This makes `statusboard.tft`.

## 5. Load it onto the screen (microSD)

1. Use a microSD card of **32 GB or less**, formatted **FAT32**. Copy only `statusboard.tft` onto it, in the top folder.
2. With the screen **unpowered**, push the card into the slot on the back of the screen.
3. Power the screen (through the D1 mini, after wiring). It shows the update progress, then a message that the update succeeded.
4. Remove power, take the card out, power again. The screen shows the page, and the D1 mini starts drawing on it.

## How the code draws (for later changes)

- `fill x,y,w,h,colour` paints a rectangle; `xstr x,y,w,h,font,ink,background,xcenter,ycenter,sta,"text"` writes text in a box with a solid background.
- `sendxy=1` makes the screen send `0x67 xH xL yH yL event FF FF FF` for each touch; the code acts on release.
- After the screen restarts it sends `0x88 FF FF FF`; the code then sets it up again and redraws everything.
- Colours are 16-bit numbers (RGB565). Navy 6473, dark 2212, green 3047, white 65535.
