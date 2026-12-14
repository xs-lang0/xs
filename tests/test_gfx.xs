-- gfx module tests. Windows run headless here, so nothing opens on screen.
import gfx
import fs
import os

os.setenv("XS_GFX", "headless")

-- colours are 0xAARRGGBB ints
assert_eq(gfx.rgb(255, 128, 0), 0xffff8000)
assert_eq(gfx.rgba(1, 2, 3, 4), 0x04010203)
assert_eq(gfx.rgb(300, -5, 7), 0xffff0007)
assert_eq(gfx.hex("#ff8000"), 0xffff8000)
assert_eq(gfx.hex("#f80"), 0xffff8800)
assert_eq(gfx.hex("ff800080"), 0x80ff8000)
assert_eq(gfx.RED, 0xffff0000)
assert_eq(gfx.CLEAR, 0)

-- a canvas starts see-through
let c = gfx.canvas(10, 8)
assert_eq(c.width(), 10)
assert_eq(c.height(), 8)
assert_eq(c.get(0, 0), 0)

-- pixels, and drawing off the edge is clipped, not an error
c.clear(gfx.BLUE)
c.pixel(3, 4, gfx.WHITE)
c.pixel(-1, 4, gfx.RED)
c.pixel(10, 0, gfx.RED)
assert_eq(c.get(3, 4), gfx.WHITE)
assert_eq(c.get(2, 4), gfx.BLUE)

-- blending: half red over blue
c.rect(0, 0, 10, 8, gfx.rgba(255, 0, 0, 128))
assert_eq(c.get(0, 0), gfx.rgb(128, 0, 127))
-- over nothing, a colour stays itself; over another see-through colour
-- the two mix by how much of each shows
let st = gfx.canvas(1, 1)
st.rect(0, 0, 1, 1, gfx.rgba(255, 255, 255, 128))
assert_eq(st.get(0, 0), gfx.rgba(255, 255, 255, 128))
st.rect(0, 0, 1, 1, gfx.rgba(0, 0, 0, 128))
assert_eq(st.get(0, 0), gfx.rgba(85, 85, 85, 192))
-- pixel() sets a pixel outright instead, so it can rub one out
st.pixel(0, 0, gfx.CLEAR)
assert_eq(st.get(0, 0), gfx.CLEAR)

-- rect, frame
c.clear(gfx.BLACK)
c.rect(2, 2, 4, 3, gfx.GREEN)
assert_eq(c.get(2, 2), gfx.GREEN)
assert_eq(c.get(5, 4), gfx.GREEN)
assert_eq(c.get(6, 4), gfx.BLACK)
assert_eq(c.get(5, 5), gfx.BLACK)
c.rect(-5, -5, 8, 8, gfx.RED)
assert_eq(c.get(2, 2), gfx.RED)
assert_eq(c.get(3, 3), gfx.GREEN)
c.clear(gfx.BLACK)
c.frame(1, 1, 5, 4, gfx.WHITE)
assert_eq(c.get(1, 1), gfx.WHITE)
assert_eq(c.get(5, 4), gfx.WHITE)
assert_eq(c.get(3, 2), gfx.BLACK)

-- lines include both ends
c.clear(gfx.BLACK)
c.line(0, 0, 9, 7, gfx.WHITE)
assert_eq(c.get(0, 0), gfx.WHITE)
assert_eq(c.get(9, 7), gfx.WHITE)
c.line(0, 7, 0, 7, gfx.RED)
assert_eq(c.get(0, 7), gfx.RED)

-- circles: radius 3 reaches 3 pixels out, not 4
let d = gfx.canvas(11, 11)
d.circle(5, 5, 3, gfx.GREEN)
assert_eq(d.get(5, 5), gfx.GREEN)
assert_eq(d.get(5, 2), gfx.GREEN)
assert_eq(d.get(8, 5), gfx.GREEN)
assert_eq(d.get(5, 1), 0)
assert_eq(d.get(9, 5), 0)
d.clear(gfx.CLEAR)
d.ring(5, 5, 3, gfx.WHITE)
assert_eq(d.get(5, 2), gfx.WHITE)
assert_eq(d.get(5, 5), 0)
d.clear(gfx.CLEAR)
d.ellipse(5, 5, 4, 2, gfx.WHITE)
assert_eq(d.get(1, 5), gfx.WHITE)
assert_eq(d.get(5, 3), gfx.WHITE)
assert_eq(d.get(5, 2), 0)

-- triangles: edges shared by two triangles are drawn once
let t = gfx.canvas(8, 8)
t.triangle(0, 0, 8, 0, 0, 8, gfx.rgba(255, 255, 255, 128))
t.triangle(8, 0, 8, 8, 0, 8, gfx.rgba(255, 255, 255, 128))
var once = true
for y in 0..8 {
    for x in 0..8 {
        if t.get(x, y) != gfx.rgba(255, 255, 255, 128) { once = false }
    }
}
assert_eq(once, true)

-- text
assert_eq(gfx.text_size("hello"), (29, 7))
assert_eq(gfx.text_size("hello", 2), (58, 14))
assert_eq(gfx.text_size("a\nbb"), (11, 15))
assert_eq(gfx.text_size(""), (0, 7))
let tc = gfx.canvas(30, 9)
tc.text(0, 0, "Hi", gfx.WHITE)
var lit = 0
for y in 0..9 {
    for x in 0..30 {
        if tc.get(x, y) == gfx.WHITE { lit += 1 }
    }
}
assert(lit > 10, "text drew pixels")
assert_eq(tc.get(29, 8), 0)

-- copies are separate canvases
let orig = gfx.canvas(4, 4)
orig.clear(gfx.RED)
let cp = orig.copy()
cp.clear(gfx.BLUE)
assert_eq(orig.get(1, 1), gfx.RED)
assert_eq(cp.get(1, 1), gfx.BLUE)

-- scaled and flipped
orig.pixel(0, 0, gfx.WHITE)
let big = orig.scaled(8, 12)
assert_eq((big.width(), big.height()), (8, 12))
assert_eq(big.get(1, 2), gfx.WHITE)
assert_eq(big.get(2, 3), gfx.RED)
assert_eq(orig.flipped().get(3, 0), gfx.WHITE)
assert_eq(orig.flipped(false).get(0, 3), gfx.WHITE)

-- draw one canvas on another, whole or a piece, with alpha
let dst = gfx.canvas(6, 6)
dst.clear(gfx.BLACK)
let src = gfx.canvas(2, 2)
src.clear(gfx.rgba(255, 255, 255, 255))
src.pixel(1, 1, gfx.CLEAR)
dst.draw(src, 1, 1)
assert_eq(dst.get(1, 1), gfx.WHITE)
assert_eq(dst.get(2, 2), gfx.BLACK)
dst.draw(src, 4, 4, 1, 0, 1, 1)
assert_eq(dst.get(4, 4), gfx.WHITE)
assert_eq(dst.get(5, 4), gfx.BLACK)
dst.draw(src, -1, -1)
assert_eq(dst.get(0, 0), gfx.BLACK)

-- PNG out and back in
let png = fs.temp_file()
let art = gfx.canvas(5, 3)
art.clear(gfx.rgba(10, 20, 30, 40))
art.pixel(4, 2, gfx.YELLOW)
art.save(png)
let back = gfx.load(png)
assert_eq((back.width(), back.height()), (5, 3))
var same = true
for y in 0..3 {
    for x in 0..5 {
        if back.get(x, y) != art.get(x, y) { same = false }
    }
}
assert_eq(same, true)
fs.remove(png)

-- images in every kind of PNG and BMP the loader reads
let fixtures = [
    ["png_palette2", 5, 3, [137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 5, 0, 0, 0, 3, 2, 3, 0, 0, 0, 38, 88, 45, 107, 0, 0, 0, 12, 80, 76, 84, 69, 10, 20, 30, 200, 100, 50, 0, 255, 0, 255, 255, 255, 90, 14, 131, 17, 0, 0, 0, 2, 116, 82, 78, 83, 0, 128, 155, 43, 78, 24, 0, 0, 0, 8, 73, 68, 65, 84, 120, 218, 99, 144, 102, 96, 204, 185, 66, 64, 33, 216, 0, 0, 0, 9, 73, 68, 65, 84, 194, 228, 234, 0, 0, 7, 35, 1, 228, 142, 235, 159, 127, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130],
        [660510, 2160616498, 4278255360, 4294967295, 660510, 2160616498, 4278255360, 4294967295, 660510, 2160616498, 4278255360, 4294967295, 660510, 2160616498, 4278255360]],
    ["png_grey1", 9, 2, [137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 9, 0, 0, 0, 2, 1, 0, 0, 0, 0, 162, 45, 203, 126, 0, 0, 0, 7, 73, 68, 65, 84, 120, 218, 99, 8, 101, 96, 92, 119, 110, 32, 224, 0, 0, 0, 7, 73, 68, 65, 84, 117, 13, 0, 3, 220, 1, 215, 220, 18, 34, 250, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130],
        [4278190080, 4294967295, 4278190080, 4294967295, 4278190080, 4294967295, 4278190080, 4294967295, 4278190080, 4294967295, 4278190080, 4294967295, 4278190080, 4294967295, 4278190080, 4294967295, 4278190080, 4294967295]],
    ["png_grey4_key", 3, 3, [137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 3, 0, 0, 0, 3, 4, 0, 0, 0, 0, 182, 179, 7, 98, 0, 0, 0, 2, 116, 82, 78, 83, 0, 5, 6, 249, 57, 183, 0, 0, 0, 8, 73, 68, 65, 84, 120, 218, 99, 96, 93, 192, 104, 49, 221, 46, 33, 186, 0, 0, 0, 9, 73, 68, 65, 84, 131, 201, 216, 0, 0, 8, 171, 1, 220, 133, 202, 169, 55, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130],
        [4278190080, 5592405, 4289374890, 4281545523, 4287137928, 4292730333, 4284900966, 4290493371, 4278190080]],
    ["png_grey16", 3, 2, [137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 3, 0, 0, 0, 2, 16, 0, 0, 0, 0, 232, 143, 229, 133, 0, 0, 0, 11, 73, 68, 65, 84, 120, 218, 99, 96, 96, 247, 83, 159, 227, 206, 200, 167, 45, 112, 184, 0, 0, 0, 11, 73, 68, 65, 84, 252, 222, 95, 193, 79, 1, 0, 20, 18, 3, 48, 1, 253, 191, 145, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130],
        [4278190080, 4283321934, 4288453788, 4278387459, 4283585106, 4288716960]],
    ["png_grey_alpha", 4, 3, [137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 4, 0, 0, 0, 3, 8, 4, 0, 0, 0, 30, 253, 102, 77, 0, 0, 0, 14, 73, 68, 65, 84, 120, 218, 99, 96, 248, 111, 243, 191, 226, 255, 150, 255, 140, 12, 196, 250, 48, 54, 0, 0, 0, 15, 73, 68, 65, 84, 179, 109, 24, 64, 144, 137, 97, 14, 4, 2, 0, 146, 123, 9, 39, 87, 196, 66, 96, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130],
        [4278190080, 4282137660, 4286085240, 4290032820, 2600468480, 2604416060, 2608363640, 2612311220, 922746880, 926694460, 930642040, 934589620]],
    ["png_rgb16_adam7", 5, 5, [137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 5, 0, 0, 0, 5, 16, 2, 0, 0, 1, 37, 154, 93, 103, 0, 0, 0, 68, 73, 68, 65, 84, 120, 218, 99, 96, 0, 2, 70, 29, 198, 211, 10, 32, 138, 137, 129, 225, 180, 2, 163, 206, 105, 133, 211, 10, 117, 58, 204, 169, 19, 64, 98, 44, 32, 49, 187, 6, 160, 178, 212, 9, 140, 58, 169, 19, 82, 39, 40, 228, 156, 86, 72, 157, 96, 191, 134, 209, 232, 4, 72, 65, 218, 4, 144, 25, 76, 32, 121, 254, 194, 215, 72, 124, 0, 0, 0, 69, 73, 68, 65, 84, 5, 32, 82, 255, 1, 179, 100, 202, 204, 27, 18, 108, 198, 39, 140, 79, 152, 109, 0, 26, 96, 116, 130, 81, 7, 164, 152, 253, 130, 49, 144, 228, 64, 33, 129, 122, 103, 68, 128, 164, 103, 68, 72, 204, 73, 157, 48, 35, 194, 128, 103, 70, 196, 140, 8, 247, 154, 211, 10, 51, 34, 226, 222, 0, 0, 50, 147, 44, 226, 44, 142, 164, 182, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130],
        [4278190081, 4281466881, 4284809217, 4288151553, 4291493889, 4278202881, 4281479688, 4284822032, 4288164376, 4291506720, 4278215937, 4281492752, 4284835104, 4288177456, 4291519807, 4278228993, 4281505816, 4284848176, 4288190535, 4291532894, 4278242049, 4281518880, 4284861247, 4288203614, 4291545982]],
    ["png_rgba_adam7", 7, 5, [137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 7, 0, 0, 0, 5, 8, 6, 0, 0, 1, 254, 157, 198, 78, 0, 0, 0, 63, 73, 68, 65, 84, 120, 218, 109, 195, 45, 18, 131, 48, 16, 134, 225, 143, 159, 19, 116, 56, 66, 68, 116, 78, 145, 25, 110, 80, 189, 134, 25, 12, 167, 136, 137, 136, 218, 27, 212, 84, 163, 215, 164, 34, 71, 192, 130, 68, 113, 131, 5, 106, 106, 250, 190, 243, 0, 80, 91, 37, 4, 91, 163, 232, 145, 74, 56, 65, 235, 3, 111, 0, 0, 0, 63, 73, 68, 65, 84, 26, 143, 108, 103, 236, 93, 139, 114, 253, 141, 52, 122, 202, 49, 81, 136, 11, 245, 177, 50, 88, 173, 199, 7, 183, 26, 244, 187, 121, 240, 244, 54, 110, 115, 183, 22, 78, 159, 6, 27, 254, 1, 88, 197, 240, 42, 158, 179, 140, 252, 146, 196, 65, 102, 30, 100, 225, 94, 78, 17, 81, 55, 32, 234, 152, 209, 239, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130],
        [671088895, 673448161, 675807427, 678166693, 680525959, 682885225, 685244491, 1509962495, 1512321761, 1514681027, 1517040293, 1519399559, 1521758825, 1524118091, 2348836095, 2351195361, 2353554627, 2355913893, 2358273159, 2360632425, 2362991691, 3187709695, 3190068961, 3192428227, 3194787493, 3197146759, 3199506025, 3201865291, 4026583295, 4028942561, 4031301827, 4033661093, 4036020359, 4038379625, 4040738891]],
    ["png_rgb_key", 4, 2, [137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 4, 0, 0, 0, 2, 8, 2, 0, 0, 0, 240, 202, 234, 52, 0, 0, 0, 6, 116, 82, 78, 83, 0, 160, 0, 0, 0, 0, 30, 129, 152, 7, 0, 0, 0, 16, 73, 68, 65, 84, 120, 218, 99, 96, 208, 96, 8, 208, 96, 88, 192, 192, 240, 65, 131, 129, 177, 161, 197, 116, 0, 0, 0, 16, 73, 68, 65, 84, 145, 65, 227, 68, 0, 3, 67, 192, 13, 144, 16, 0, 62, 247, 5, 58, 91, 207, 9, 141, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130],
        [4278200320, 4283443200, 10485760, 4293928960, 4278200520, 4283443400, 4288676040, 4293929160]],
    ["bmp24", 3, 2, [66, 77, 78, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 3, 0, 0, 0, 2, 0, 0, 0, 1, 0, 24, 0, 0, 0, 0, 0, 24, 0, 0, 0, 19, 11, 0, 0, 19, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 50, 120, 0, 50, 120, 90, 50, 120, 180, 0, 0, 0, 50, 0, 0, 50, 0, 90, 50, 0, 180, 0, 0, 0],
        [4278190130, 4284088370, 4289986610, 4278220850, 4284119090, 4290017330]],
    ["bmp8", 3, 3, [66, 77, 78, 0, 0, 0, 0, 0, 0, 0, 66, 0, 0, 0, 40, 0, 0, 0, 3, 0, 0, 0, 3, 0, 0, 0, 1, 0, 8, 0, 0, 0, 0, 0, 12, 0, 0, 0, 19, 11, 0, 0, 19, 11, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 0, 255, 0, 0, 0, 199, 99, 9, 0, 1, 2, 0, 0, 2, 0, 1, 0, 0, 1, 2, 0],
        [4294901760, 4278190335, 4278805447, 4278805447, 4294901760, 4278190335, 4278190335, 4278805447, 4294901760]],
    ["bmp32", 2, 2, [66, 77, 70, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0, 2, 0, 0, 0, 254, 255, 255, 255, 1, 0, 32, 0, 0, 0, 0, 0, 16, 0, 0, 0, 19, 11, 0, 0, 19, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 77, 0, 0, 0, 77, 0, 200, 0, 77, 200, 0, 0, 77, 200, 200, 0],
        [4278190157, 4291297357, 4278241357, 4291348557]],
    ["bmp32_fields", 2, 2, [66, 77, 154, 0, 0, 0, 0, 0, 0, 0, 138, 0, 0, 0, 124, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0, 1, 0, 32, 0, 3, 0, 0, 0, 16, 0, 0, 0, 19, 11, 0, 0, 19, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 0, 0, 0, 0, 255, 0, 0, 0, 0, 255, 255, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 100, 0, 200, 77, 200, 200, 200, 77, 100, 0, 0, 77, 200, 200, 0, 77],
        [1677721677, 3368550477, 1677772877, 3368601677]],
    ["bmp16_565", 3, 1, [66, 77, 74, 0, 0, 0, 0, 0, 0, 0, 66, 0, 0, 0, 40, 0, 0, 0, 3, 0, 0, 0, 1, 0, 0, 0, 1, 0, 16, 0, 3, 0, 0, 0, 8, 0, 0, 0, 19, 11, 0, 0, 19, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 248, 0, 0, 224, 7, 0, 0, 31, 0, 0, 0, 224, 255, 31, 0, 8, 132, 0, 0],
        [4294967040, 4278190335, 4286808385]],
]
for fx in fixtures {
    let path = fs.temp_file()
    fs.write_bytes(path, fx[3])
    let img = gfx.load(path)
    fs.remove(path)
    assert_eq((img.width(), img.height()), (fx[1], fx[2]))
    var bad = 0
    for i in 0..len(fx[4]) {
        if img.get(i % fx[1], i / fx[1]) != fx[4][i] { bad += 1 }
    }
    if bad > 0 { println("{fx[0]}: {bad} pixels differ") }
    assert_eq(bad, 0)
}

-- errors are GfxError, and can be caught
fn kind_of(f) {
    try { f() } catch e { return e.kind }
    return "none"
}
assert_eq(kind_of(fn() { gfx.canvas(0, 4) }), "GfxError")
assert_eq(kind_of(fn() { gfx.hex("nope") }), "GfxError")
assert_eq(c.get(10, 0), gfx.CLEAR)
assert_eq(c.get(-1, 3), gfx.CLEAR)
assert_eq(kind_of(fn() { gfx.load("no/such/image.png") }), "GfxError")
let junk = fs.temp_file()
fs.write(junk, "not an image")
assert_eq(kind_of(fn() { gfx.load(junk) }), "GfxError")
fs.remove(junk)

-- a window without a screen: frames still count, nothing comes in
assert_eq(gfx.backend(), "headless")
let win = gfx.window(32, 24, "test", 2)
assert_eq((win.width(), win.height()), (32, 24))
assert_eq(win.open(), true)
win.limit(0)
for i in 0..3 {
    win.clear(gfx.BLUE)
    win.circle(16, 12, 5, gfx.WHITE)
    win.present()
}
assert_eq(win.frames(), 3)
assert_eq(win.events(), [])
assert_eq(win.key_down("space"), false)
assert_eq(win.mouse_down(), false)
assert_eq(win.get(16, 12), gfx.WHITE)
win.title("renamed")
win.close()
assert_eq(win.open(), false)
-- a loop that closes the window still reaches present() once: that's fine
win.present()
assert_eq(win.frames(), 3)

-- XS_GFX_FRAMES closes a window after that many frames
os.setenv("XS_GFX_FRAMES", "4")
let auto = gfx.window(8, 8)
var n = 0
while auto.open() {
    auto.present()
    n += 1
}
assert_eq(n, 4)

println("gfx ok")
