/**
 * Kerning
 *
 * Shows how kerning tightens the spacing between specific glyph pairs.
 * The large words below contain many kerned pairs (AV, To, Wa, LT, Yo, ...)
 * so the effect is easy to see.
 */

PFont font;

void setup() {
   size(640, 480);
   font = createFont("DejaVuSans.ttf", 48);
   textFont(font);
   noLoop();
}

void draw() {
   background(24, 26, 32);

   // A few short pairs and longer words that exercise common kern pairs.
   const char *words[] = {
      "AVATAR",
      "Typography",
      "Wavelength",
      "To Victory",
      "Yo-Yo",
      "LT: A Very Tight Fit",
   };
   const int count = sizeof(words) / sizeof(words[0]);

   // Cycle through a warm-to-cool palette for visual interest.
   const color palette[] = {
      color(255, 107, 107),
      color(255, 176, 59),
      color(255, 236, 95),
      color(107, 224, 144),
      color(95, 200, 255),
      color(179, 136, 255),
   };
   const int paletteCount = sizeof(palette) / sizeof(palette[0]);

   textSize(20);
   fill(180);
   text("Kerning demo", 40, 40);

   textSize(48);
   textFont(font);
   for (int i = 0; i < count; ++i) {
      float y = 100 + i * 62;
      fill(palette[i % paletteCount]);
      text(words[i], 40, y);
   }
}
