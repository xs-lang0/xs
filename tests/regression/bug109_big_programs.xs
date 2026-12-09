-- skip-backend: xs.wasm (nests deeper than a wasm engine's call stack allows)
-- bug109: bigger programs. The VM's compiler kept 256 locals a
-- function and 256 upvalues; C kept 128 function signatures and
-- lambdas, 16 captures a closure and 64 try handlers; wasm kept 32
-- captures, 64 struct fields and enum variants and 512 locals; the
-- JIT's spill slots wrapped past 127 and wrote over the C stack; and a
-- field many struct types share made each wasm access test every type.
-- Nesting deep enough to run off the C stack is a parse error now.

fn many_locals() {
    let v0 = 0
    let v1 = 1
    let v2 = 2
    let v3 = 3
    let v4 = 4
    let v5 = 5
    let v6 = 6
    let v7 = 7
    let v8 = 8
    let v9 = 9
    let v10 = 10
    let v11 = 11
    let v12 = 12
    let v13 = 13
    let v14 = 14
    let v15 = 15
    let v16 = 16
    let v17 = 17
    let v18 = 18
    let v19 = 19
    let v20 = 20
    let v21 = 21
    let v22 = 22
    let v23 = 23
    let v24 = 24
    let v25 = 25
    let v26 = 26
    let v27 = 27
    let v28 = 28
    let v29 = 29
    let v30 = 30
    let v31 = 31
    let v32 = 32
    let v33 = 33
    let v34 = 34
    let v35 = 35
    let v36 = 36
    let v37 = 37
    let v38 = 38
    let v39 = 39
    let v40 = 40
    let v41 = 41
    let v42 = 42
    let v43 = 43
    let v44 = 44
    let v45 = 45
    let v46 = 46
    let v47 = 47
    let v48 = 48
    let v49 = 49
    let v50 = 50
    let v51 = 51
    let v52 = 52
    let v53 = 53
    let v54 = 54
    let v55 = 55
    let v56 = 56
    let v57 = 57
    let v58 = 58
    let v59 = 59
    let v60 = 60
    let v61 = 61
    let v62 = 62
    let v63 = 63
    let v64 = 64
    let v65 = 65
    let v66 = 66
    let v67 = 67
    let v68 = 68
    let v69 = 69
    let v70 = 70
    let v71 = 71
    let v72 = 72
    let v73 = 73
    let v74 = 74
    let v75 = 75
    let v76 = 76
    let v77 = 77
    let v78 = 78
    let v79 = 79
    let v80 = 80
    let v81 = 81
    let v82 = 82
    let v83 = 83
    let v84 = 84
    let v85 = 85
    let v86 = 86
    let v87 = 87
    let v88 = 88
    let v89 = 89
    let v90 = 90
    let v91 = 91
    let v92 = 92
    let v93 = 93
    let v94 = 94
    let v95 = 95
    let v96 = 96
    let v97 = 97
    let v98 = 98
    let v99 = 99
    let v100 = 100
    let v101 = 101
    let v102 = 102
    let v103 = 103
    let v104 = 104
    let v105 = 105
    let v106 = 106
    let v107 = 107
    let v108 = 108
    let v109 = 109
    let v110 = 110
    let v111 = 111
    let v112 = 112
    let v113 = 113
    let v114 = 114
    let v115 = 115
    let v116 = 116
    let v117 = 117
    let v118 = 118
    let v119 = 119
    let v120 = 120
    let v121 = 121
    let v122 = 122
    let v123 = 123
    let v124 = 124
    let v125 = 125
    let v126 = 126
    let v127 = 127
    let v128 = 128
    let v129 = 129
    let v130 = 130
    let v131 = 131
    let v132 = 132
    let v133 = 133
    let v134 = 134
    let v135 = 135
    let v136 = 136
    let v137 = 137
    let v138 = 138
    let v139 = 139
    let v140 = 140
    let v141 = 141
    let v142 = 142
    let v143 = 143
    let v144 = 144
    let v145 = 145
    let v146 = 146
    let v147 = 147
    let v148 = 148
    let v149 = 149
    let v150 = 150
    let v151 = 151
    let v152 = 152
    let v153 = 153
    let v154 = 154
    let v155 = 155
    let v156 = 156
    let v157 = 157
    let v158 = 158
    let v159 = 159
    let v160 = 160
    let v161 = 161
    let v162 = 162
    let v163 = 163
    let v164 = 164
    let v165 = 165
    let v166 = 166
    let v167 = 167
    let v168 = 168
    let v169 = 169
    let v170 = 170
    let v171 = 171
    let v172 = 172
    let v173 = 173
    let v174 = 174
    let v175 = 175
    let v176 = 176
    let v177 = 177
    let v178 = 178
    let v179 = 179
    let v180 = 180
    let v181 = 181
    let v182 = 182
    let v183 = 183
    let v184 = 184
    let v185 = 185
    let v186 = 186
    let v187 = 187
    let v188 = 188
    let v189 = 189
    let v190 = 190
    let v191 = 191
    let v192 = 192
    let v193 = 193
    let v194 = 194
    let v195 = 195
    let v196 = 196
    let v197 = 197
    let v198 = 198
    let v199 = 199
    let v200 = 200
    let v201 = 201
    let v202 = 202
    let v203 = 203
    let v204 = 204
    let v205 = 205
    let v206 = 206
    let v207 = 207
    let v208 = 208
    let v209 = 209
    let v210 = 210
    let v211 = 211
    let v212 = 212
    let v213 = 213
    let v214 = 214
    let v215 = 215
    let v216 = 216
    let v217 = 217
    let v218 = 218
    let v219 = 219
    let v220 = 220
    let v221 = 221
    let v222 = 222
    let v223 = 223
    let v224 = 224
    let v225 = 225
    let v226 = 226
    let v227 = 227
    let v228 = 228
    let v229 = 229
    let v230 = 230
    let v231 = 231
    let v232 = 232
    let v233 = 233
    let v234 = 234
    let v235 = 235
    let v236 = 236
    let v237 = 237
    let v238 = 238
    let v239 = 239
    let v240 = 240
    let v241 = 241
    let v242 = 242
    let v243 = 243
    let v244 = 244
    let v245 = 245
    let v246 = 246
    let v247 = 247
    let v248 = 248
    let v249 = 249
    let v250 = 250
    let v251 = 251
    let v252 = 252
    let v253 = 253
    let v254 = 254
    let v255 = 255
    let v256 = 256
    let v257 = 257
    let v258 = 258
    let v259 = 259
    let v260 = 260
    let v261 = 261
    let v262 = 262
    let v263 = 263
    let v264 = 264
    let v265 = 265
    let v266 = 266
    let v267 = 267
    let v268 = 268
    let v269 = 269
    let v270 = 270
    let v271 = 271
    let v272 = 272
    let v273 = 273
    let v274 = 274
    let v275 = 275
    let v276 = 276
    let v277 = 277
    let v278 = 278
    let v279 = 279
    let v280 = 280
    let v281 = 281
    let v282 = 282
    let v283 = 283
    let v284 = 284
    let v285 = 285
    let v286 = 286
    let v287 = 287
    let v288 = 288
    let v289 = 289
    let v290 = 290
    let v291 = 291
    let v292 = 292
    let v293 = 293
    let v294 = 294
    let v295 = 295
    let v296 = 296
    let v297 = 297
    let v298 = 298
    let v299 = 299
    return v0 + v1 + v2 + v3 + v4 + v5 + v6 + v7 + v8 + v9 + v10 + v11 + v12 + v13 + v14 + v15 + v16 + v17 + v18 + v19 + v20 + v21 + v22 + v23 + v24 + v25 + v26 + v27 + v28 + v29 + v30 + v31 + v32 + v33 + v34 + v35 + v36 + v37 + v38 + v39 + v40 + v41 + v42 + v43 + v44 + v45 + v46 + v47 + v48 + v49 + v50 + v51 + v52 + v53 + v54 + v55 + v56 + v57 + v58 + v59 + v60 + v61 + v62 + v63 + v64 + v65 + v66 + v67 + v68 + v69 + v70 + v71 + v72 + v73 + v74 + v75 + v76 + v77 + v78 + v79 + v80 + v81 + v82 + v83 + v84 + v85 + v86 + v87 + v88 + v89 + v90 + v91 + v92 + v93 + v94 + v95 + v96 + v97 + v98 + v99 + v100 + v101 + v102 + v103 + v104 + v105 + v106 + v107 + v108 + v109 + v110 + v111 + v112 + v113 + v114 + v115 + v116 + v117 + v118 + v119 + v120 + v121 + v122 + v123 + v124 + v125 + v126 + v127 + v128 + v129 + v130 + v131 + v132 + v133 + v134 + v135 + v136 + v137 + v138 + v139 + v140 + v141 + v142 + v143 + v144 + v145 + v146 + v147 + v148 + v149 + v150 + v151 + v152 + v153 + v154 + v155 + v156 + v157 + v158 + v159 + v160 + v161 + v162 + v163 + v164 + v165 + v166 + v167 + v168 + v169 + v170 + v171 + v172 + v173 + v174 + v175 + v176 + v177 + v178 + v179 + v180 + v181 + v182 + v183 + v184 + v185 + v186 + v187 + v188 + v189 + v190 + v191 + v192 + v193 + v194 + v195 + v196 + v197 + v198 + v199 + v200 + v201 + v202 + v203 + v204 + v205 + v206 + v207 + v208 + v209 + v210 + v211 + v212 + v213 + v214 + v215 + v216 + v217 + v218 + v219 + v220 + v221 + v222 + v223 + v224 + v225 + v226 + v227 + v228 + v229 + v230 + v231 + v232 + v233 + v234 + v235 + v236 + v237 + v238 + v239 + v240 + v241 + v242 + v243 + v244 + v245 + v246 + v247 + v248 + v249 + v250 + v251 + v252 + v253 + v254 + v255 + v256 + v257 + v258 + v259 + v260 + v261 + v262 + v263 + v264 + v265 + v266 + v267 + v268 + v269 + v270 + v271 + v272 + v273 + v274 + v275 + v276 + v277 + v278 + v279 + v280 + v281 + v282 + v283 + v284 + v285 + v286 + v287 + v288 + v289 + v290 + v291 + v292 + v293 + v294 + v295 + v296 + v297 + v298 + v299
}
assert_eq(repr(many_locals()), "44850")
let g0 = 0
let g1 = 1
let g2 = 2
let g3 = 3
let g4 = 4
let g5 = 5
let g6 = 6
let g7 = 7
let g8 = 8
let g9 = 9
let g10 = 10
let g11 = 11
let g12 = 12
let g13 = 13
let g14 = 14
let g15 = 15
let g16 = 16
let g17 = 17
let g18 = 18
let g19 = 19
let g20 = 20
let g21 = 21
let g22 = 22
let g23 = 23
let g24 = 24
let g25 = 25
let g26 = 26
let g27 = 27
let g28 = 28
let g29 = 29
let g30 = 30
let g31 = 31
let g32 = 32
let g33 = 33
let g34 = 34
let g35 = 35
let g36 = 36
let g37 = 37
let g38 = 38
let g39 = 39
let g40 = 40
let g41 = 41
let g42 = 42
let g43 = 43
let g44 = 44
let g45 = 45
let g46 = 46
let g47 = 47
let g48 = 48
let g49 = 49
let g50 = 50
let g51 = 51
let g52 = 52
let g53 = 53
let g54 = 54
let g55 = 55
let g56 = 56
let g57 = 57
let g58 = 58
let g59 = 59
let g60 = 60
let g61 = 61
let g62 = 62
let g63 = 63
let g64 = 64
let g65 = 65
let g66 = 66
let g67 = 67
let g68 = 68
let g69 = 69
let g70 = 70
let g71 = 71
let g72 = 72
let g73 = 73
let g74 = 74
let g75 = 75
let g76 = 76
let g77 = 77
let g78 = 78
let g79 = 79
let g80 = 80
let g81 = 81
let g82 = 82
let g83 = 83
let g84 = 84
let g85 = 85
let g86 = 86
let g87 = 87
let g88 = 88
let g89 = 89
let g90 = 90
let g91 = 91
let g92 = 92
let g93 = 93
let g94 = 94
let g95 = 95
let g96 = 96
let g97 = 97
let g98 = 98
let g99 = 99
let g100 = 100
let g101 = 101
let g102 = 102
let g103 = 103
let g104 = 104
let g105 = 105
let g106 = 106
let g107 = 107
let g108 = 108
let g109 = 109
let g110 = 110
let g111 = 111
let g112 = 112
let g113 = 113
let g114 = 114
let g115 = 115
let g116 = 116
let g117 = 117
let g118 = 118
let g119 = 119
let g120 = 120
let g121 = 121
let g122 = 122
let g123 = 123
let g124 = 124
let g125 = 125
let g126 = 126
let g127 = 127
let g128 = 128
let g129 = 129
let g130 = 130
let g131 = 131
let g132 = 132
let g133 = 133
let g134 = 134
let g135 = 135
let g136 = 136
let g137 = 137
let g138 = 138
let g139 = 139
let g140 = 140
let g141 = 141
let g142 = 142
let g143 = 143
let g144 = 144
let g145 = 145
let g146 = 146
let g147 = 147
let g148 = 148
let g149 = 149
let g150 = 150
let g151 = 151
let g152 = 152
let g153 = 153
let g154 = 154
let g155 = 155
let g156 = 156
let g157 = 157
let g158 = 158
let g159 = 159
let g160 = 160
let g161 = 161
let g162 = 162
let g163 = 163
let g164 = 164
let g165 = 165
let g166 = 166
let g167 = 167
let g168 = 168
let g169 = 169
let g170 = 170
let g171 = 171
let g172 = 172
let g173 = 173
let g174 = 174
let g175 = 175
let g176 = 176
let g177 = 177
let g178 = 178
let g179 = 179
let g180 = 180
let g181 = 181
let g182 = 182
let g183 = 183
let g184 = 184
let g185 = 185
let g186 = 186
let g187 = 187
let g188 = 188
let g189 = 189
let g190 = 190
let g191 = 191
let g192 = 192
let g193 = 193
let g194 = 194
let g195 = 195
let g196 = 196
let g197 = 197
let g198 = 198
let g199 = 199
let g200 = 200
let g201 = 201
let g202 = 202
let g203 = 203
let g204 = 204
let g205 = 205
let g206 = 206
let g207 = 207
let g208 = 208
let g209 = 209
let g210 = 210
let g211 = 211
let g212 = 212
let g213 = 213
let g214 = 214
let g215 = 215
let g216 = 216
let g217 = 217
let g218 = 218
let g219 = 219
let g220 = 220
let g221 = 221
let g222 = 222
let g223 = 223
let g224 = 224
let g225 = 225
let g226 = 226
let g227 = 227
let g228 = 228
let g229 = 229
let g230 = 230
let g231 = 231
let g232 = 232
let g233 = 233
let g234 = 234
let g235 = 235
let g236 = 236
let g237 = 237
let g238 = 238
let g239 = 239
let g240 = 240
let g241 = 241
let g242 = 242
let g243 = 243
let g244 = 244
let g245 = 245
let g246 = 246
let g247 = 247
let g248 = 248
let g249 = 249
let g250 = 250
let g251 = 251
let g252 = 252
let g253 = 253
let g254 = 254
let g255 = 255
let g256 = 256
let g257 = 257
let g258 = 258
let g259 = 259
let g260 = 260
let g261 = 261
let g262 = 262
let g263 = 263
let g264 = 264
let g265 = 265
let g266 = 266
let g267 = 267
let g268 = 268
let g269 = 269
let g270 = 270
let g271 = 271
let g272 = 272
let g273 = 273
let g274 = 274
let g275 = 275
let g276 = 276
let g277 = 277
let g278 = 278
let g279 = 279
let g280 = 280
let g281 = 281
let g282 = 282
let g283 = 283
let g284 = 284
let g285 = 285
let g286 = 286
let g287 = 287
let g288 = 288
let g289 = 289
let g290 = 290
let g291 = 291
let g292 = 292
let g293 = 293
let g294 = 294
let g295 = 295
let g296 = 296
let g297 = 297
let g298 = 298
let g299 = 299
fn sum_globals() { return g0 + g1 + g2 + g3 + g4 + g5 + g6 + g7 + g8 + g9 + g10 + g11 + g12 + g13 + g14 + g15 + g16 + g17 + g18 + g19 + g20 + g21 + g22 + g23 + g24 + g25 + g26 + g27 + g28 + g29 + g30 + g31 + g32 + g33 + g34 + g35 + g36 + g37 + g38 + g39 + g40 + g41 + g42 + g43 + g44 + g45 + g46 + g47 + g48 + g49 + g50 + g51 + g52 + g53 + g54 + g55 + g56 + g57 + g58 + g59 + g60 + g61 + g62 + g63 + g64 + g65 + g66 + g67 + g68 + g69 + g70 + g71 + g72 + g73 + g74 + g75 + g76 + g77 + g78 + g79 + g80 + g81 + g82 + g83 + g84 + g85 + g86 + g87 + g88 + g89 + g90 + g91 + g92 + g93 + g94 + g95 + g96 + g97 + g98 + g99 + g100 + g101 + g102 + g103 + g104 + g105 + g106 + g107 + g108 + g109 + g110 + g111 + g112 + g113 + g114 + g115 + g116 + g117 + g118 + g119 + g120 + g121 + g122 + g123 + g124 + g125 + g126 + g127 + g128 + g129 + g130 + g131 + g132 + g133 + g134 + g135 + g136 + g137 + g138 + g139 + g140 + g141 + g142 + g143 + g144 + g145 + g146 + g147 + g148 + g149 + g150 + g151 + g152 + g153 + g154 + g155 + g156 + g157 + g158 + g159 + g160 + g161 + g162 + g163 + g164 + g165 + g166 + g167 + g168 + g169 + g170 + g171 + g172 + g173 + g174 + g175 + g176 + g177 + g178 + g179 + g180 + g181 + g182 + g183 + g184 + g185 + g186 + g187 + g188 + g189 + g190 + g191 + g192 + g193 + g194 + g195 + g196 + g197 + g198 + g199 + g200 + g201 + g202 + g203 + g204 + g205 + g206 + g207 + g208 + g209 + g210 + g211 + g212 + g213 + g214 + g215 + g216 + g217 + g218 + g219 + g220 + g221 + g222 + g223 + g224 + g225 + g226 + g227 + g228 + g229 + g230 + g231 + g232 + g233 + g234 + g235 + g236 + g237 + g238 + g239 + g240 + g241 + g242 + g243 + g244 + g245 + g246 + g247 + g248 + g249 + g250 + g251 + g252 + g253 + g254 + g255 + g256 + g257 + g258 + g259 + g260 + g261 + g262 + g263 + g264 + g265 + g266 + g267 + g268 + g269 + g270 + g271 + g272 + g273 + g274 + g275 + g276 + g277 + g278 + g279 + g280 + g281 + g282 + g283 + g284 + g285 + g286 + g287 + g288 + g289 + g290 + g291 + g292 + g293 + g294 + g295 + g296 + g297 + g298 + g299 }
assert_eq(repr(sum_globals()), "44850")
fn f0(x) { return x + 0 }
fn f1(x) { return x + 1 }
fn f2(x) { return x + 2 }
fn f3(x) { return x + 3 }
fn f4(x) { return x + 4 }
fn f5(x) { return x + 5 }
fn f6(x) { return x + 6 }
fn f7(x) { return x + 7 }
fn f8(x) { return x + 8 }
fn f9(x) { return x + 9 }
fn f10(x) { return x + 10 }
fn f11(x) { return x + 11 }
fn f12(x) { return x + 12 }
fn f13(x) { return x + 13 }
fn f14(x) { return x + 14 }
fn f15(x) { return x + 15 }
fn f16(x) { return x + 16 }
fn f17(x) { return x + 17 }
fn f18(x) { return x + 18 }
fn f19(x) { return x + 19 }
fn f20(x) { return x + 20 }
fn f21(x) { return x + 21 }
fn f22(x) { return x + 22 }
fn f23(x) { return x + 23 }
fn f24(x) { return x + 24 }
fn f25(x) { return x + 25 }
fn f26(x) { return x + 26 }
fn f27(x) { return x + 27 }
fn f28(x) { return x + 28 }
fn f29(x) { return x + 29 }
fn f30(x) { return x + 30 }
fn f31(x) { return x + 31 }
fn f32(x) { return x + 32 }
fn f33(x) { return x + 33 }
fn f34(x) { return x + 34 }
fn f35(x) { return x + 35 }
fn f36(x) { return x + 36 }
fn f37(x) { return x + 37 }
fn f38(x) { return x + 38 }
fn f39(x) { return x + 39 }
fn f40(x) { return x + 40 }
fn f41(x) { return x + 41 }
fn f42(x) { return x + 42 }
fn f43(x) { return x + 43 }
fn f44(x) { return x + 44 }
fn f45(x) { return x + 45 }
fn f46(x) { return x + 46 }
fn f47(x) { return x + 47 }
fn f48(x) { return x + 48 }
fn f49(x) { return x + 49 }
fn f50(x) { return x + 50 }
fn f51(x) { return x + 51 }
fn f52(x) { return x + 52 }
fn f53(x) { return x + 53 }
fn f54(x) { return x + 54 }
fn f55(x) { return x + 55 }
fn f56(x) { return x + 56 }
fn f57(x) { return x + 57 }
fn f58(x) { return x + 58 }
fn f59(x) { return x + 59 }
fn f60(x) { return x + 60 }
fn f61(x) { return x + 61 }
fn f62(x) { return x + 62 }
fn f63(x) { return x + 63 }
fn f64(x) { return x + 64 }
fn f65(x) { return x + 65 }
fn f66(x) { return x + 66 }
fn f67(x) { return x + 67 }
fn f68(x) { return x + 68 }
fn f69(x) { return x + 69 }
fn f70(x) { return x + 70 }
fn f71(x) { return x + 71 }
fn f72(x) { return x + 72 }
fn f73(x) { return x + 73 }
fn f74(x) { return x + 74 }
fn f75(x) { return x + 75 }
fn f76(x) { return x + 76 }
fn f77(x) { return x + 77 }
fn f78(x) { return x + 78 }
fn f79(x) { return x + 79 }
fn f80(x) { return x + 80 }
fn f81(x) { return x + 81 }
fn f82(x) { return x + 82 }
fn f83(x) { return x + 83 }
fn f84(x) { return x + 84 }
fn f85(x) { return x + 85 }
fn f86(x) { return x + 86 }
fn f87(x) { return x + 87 }
fn f88(x) { return x + 88 }
fn f89(x) { return x + 89 }
fn f90(x) { return x + 90 }
fn f91(x) { return x + 91 }
fn f92(x) { return x + 92 }
fn f93(x) { return x + 93 }
fn f94(x) { return x + 94 }
fn f95(x) { return x + 95 }
fn f96(x) { return x + 96 }
fn f97(x) { return x + 97 }
fn f98(x) { return x + 98 }
fn f99(x) { return x + 99 }
fn f100(x) { return x + 100 }
fn f101(x) { return x + 101 }
fn f102(x) { return x + 102 }
fn f103(x) { return x + 103 }
fn f104(x) { return x + 104 }
fn f105(x) { return x + 105 }
fn f106(x) { return x + 106 }
fn f107(x) { return x + 107 }
fn f108(x) { return x + 108 }
fn f109(x) { return x + 109 }
fn f110(x) { return x + 110 }
fn f111(x) { return x + 111 }
fn f112(x) { return x + 112 }
fn f113(x) { return x + 113 }
fn f114(x) { return x + 114 }
fn f115(x) { return x + 115 }
fn f116(x) { return x + 116 }
fn f117(x) { return x + 117 }
fn f118(x) { return x + 118 }
fn f119(x) { return x + 119 }
fn f120(x) { return x + 120 }
fn f121(x) { return x + 121 }
fn f122(x) { return x + 122 }
fn f123(x) { return x + 123 }
fn f124(x) { return x + 124 }
fn f125(x) { return x + 125 }
fn f126(x) { return x + 126 }
fn f127(x) { return x + 127 }
fn f128(x) { return x + 128 }
fn f129(x) { return x + 129 }
fn f130(x) { return x + 130 }
fn f131(x) { return x + 131 }
fn f132(x) { return x + 132 }
fn f133(x) { return x + 133 }
fn f134(x) { return x + 134 }
fn f135(x) { return x + 135 }
fn f136(x) { return x + 136 }
fn f137(x) { return x + 137 }
fn f138(x) { return x + 138 }
fn f139(x) { return x + 139 }
fn f140(x) { return x + 140 }
fn f141(x) { return x + 141 }
fn f142(x) { return x + 142 }
fn f143(x) { return x + 143 }
fn f144(x) { return x + 144 }
fn f145(x) { return x + 145 }
fn f146(x) { return x + 146 }
fn f147(x) { return x + 147 }
fn f148(x) { return x + 148 }
fn f149(x) { return x + 149 }
fn f150(x) { return x + 150 }
fn f151(x) { return x + 151 }
fn f152(x) { return x + 152 }
fn f153(x) { return x + 153 }
fn f154(x) { return x + 154 }
fn f155(x) { return x + 155 }
fn f156(x) { return x + 156 }
fn f157(x) { return x + 157 }
fn f158(x) { return x + 158 }
fn f159(x) { return x + 159 }
fn f160(x) { return x + 160 }
fn f161(x) { return x + 161 }
fn f162(x) { return x + 162 }
fn f163(x) { return x + 163 }
fn f164(x) { return x + 164 }
fn f165(x) { return x + 165 }
fn f166(x) { return x + 166 }
fn f167(x) { return x + 167 }
fn f168(x) { return x + 168 }
fn f169(x) { return x + 169 }
fn f170(x) { return x + 170 }
fn f171(x) { return x + 171 }
fn f172(x) { return x + 172 }
fn f173(x) { return x + 173 }
fn f174(x) { return x + 174 }
fn f175(x) { return x + 175 }
fn f176(x) { return x + 176 }
fn f177(x) { return x + 177 }
fn f178(x) { return x + 178 }
fn f179(x) { return x + 179 }
fn f180(x) { return x + 180 }
fn f181(x) { return x + 181 }
fn f182(x) { return x + 182 }
fn f183(x) { return x + 183 }
fn f184(x) { return x + 184 }
fn f185(x) { return x + 185 }
fn f186(x) { return x + 186 }
fn f187(x) { return x + 187 }
fn f188(x) { return x + 188 }
fn f189(x) { return x + 189 }
fn f190(x) { return x + 190 }
fn f191(x) { return x + 191 }
fn f192(x) { return x + 192 }
fn f193(x) { return x + 193 }
fn f194(x) { return x + 194 }
fn f195(x) { return x + 195 }
fn f196(x) { return x + 196 }
fn f197(x) { return x + 197 }
fn f198(x) { return x + 198 }
fn f199(x) { return x + 199 }
var tf = 0
tf = tf + f0(1)
tf = tf + f1(1)
tf = tf + f2(1)
tf = tf + f3(1)
tf = tf + f4(1)
tf = tf + f5(1)
tf = tf + f6(1)
tf = tf + f7(1)
tf = tf + f8(1)
tf = tf + f9(1)
tf = tf + f10(1)
tf = tf + f11(1)
tf = tf + f12(1)
tf = tf + f13(1)
tf = tf + f14(1)
tf = tf + f15(1)
tf = tf + f16(1)
tf = tf + f17(1)
tf = tf + f18(1)
tf = tf + f19(1)
tf = tf + f20(1)
tf = tf + f21(1)
tf = tf + f22(1)
tf = tf + f23(1)
tf = tf + f24(1)
tf = tf + f25(1)
tf = tf + f26(1)
tf = tf + f27(1)
tf = tf + f28(1)
tf = tf + f29(1)
tf = tf + f30(1)
tf = tf + f31(1)
tf = tf + f32(1)
tf = tf + f33(1)
tf = tf + f34(1)
tf = tf + f35(1)
tf = tf + f36(1)
tf = tf + f37(1)
tf = tf + f38(1)
tf = tf + f39(1)
tf = tf + f40(1)
tf = tf + f41(1)
tf = tf + f42(1)
tf = tf + f43(1)
tf = tf + f44(1)
tf = tf + f45(1)
tf = tf + f46(1)
tf = tf + f47(1)
tf = tf + f48(1)
tf = tf + f49(1)
tf = tf + f50(1)
tf = tf + f51(1)
tf = tf + f52(1)
tf = tf + f53(1)
tf = tf + f54(1)
tf = tf + f55(1)
tf = tf + f56(1)
tf = tf + f57(1)
tf = tf + f58(1)
tf = tf + f59(1)
tf = tf + f60(1)
tf = tf + f61(1)
tf = tf + f62(1)
tf = tf + f63(1)
tf = tf + f64(1)
tf = tf + f65(1)
tf = tf + f66(1)
tf = tf + f67(1)
tf = tf + f68(1)
tf = tf + f69(1)
tf = tf + f70(1)
tf = tf + f71(1)
tf = tf + f72(1)
tf = tf + f73(1)
tf = tf + f74(1)
tf = tf + f75(1)
tf = tf + f76(1)
tf = tf + f77(1)
tf = tf + f78(1)
tf = tf + f79(1)
tf = tf + f80(1)
tf = tf + f81(1)
tf = tf + f82(1)
tf = tf + f83(1)
tf = tf + f84(1)
tf = tf + f85(1)
tf = tf + f86(1)
tf = tf + f87(1)
tf = tf + f88(1)
tf = tf + f89(1)
tf = tf + f90(1)
tf = tf + f91(1)
tf = tf + f92(1)
tf = tf + f93(1)
tf = tf + f94(1)
tf = tf + f95(1)
tf = tf + f96(1)
tf = tf + f97(1)
tf = tf + f98(1)
tf = tf + f99(1)
tf = tf + f100(1)
tf = tf + f101(1)
tf = tf + f102(1)
tf = tf + f103(1)
tf = tf + f104(1)
tf = tf + f105(1)
tf = tf + f106(1)
tf = tf + f107(1)
tf = tf + f108(1)
tf = tf + f109(1)
tf = tf + f110(1)
tf = tf + f111(1)
tf = tf + f112(1)
tf = tf + f113(1)
tf = tf + f114(1)
tf = tf + f115(1)
tf = tf + f116(1)
tf = tf + f117(1)
tf = tf + f118(1)
tf = tf + f119(1)
tf = tf + f120(1)
tf = tf + f121(1)
tf = tf + f122(1)
tf = tf + f123(1)
tf = tf + f124(1)
tf = tf + f125(1)
tf = tf + f126(1)
tf = tf + f127(1)
tf = tf + f128(1)
tf = tf + f129(1)
tf = tf + f130(1)
tf = tf + f131(1)
tf = tf + f132(1)
tf = tf + f133(1)
tf = tf + f134(1)
tf = tf + f135(1)
tf = tf + f136(1)
tf = tf + f137(1)
tf = tf + f138(1)
tf = tf + f139(1)
tf = tf + f140(1)
tf = tf + f141(1)
tf = tf + f142(1)
tf = tf + f143(1)
tf = tf + f144(1)
tf = tf + f145(1)
tf = tf + f146(1)
tf = tf + f147(1)
tf = tf + f148(1)
tf = tf + f149(1)
tf = tf + f150(1)
tf = tf + f151(1)
tf = tf + f152(1)
tf = tf + f153(1)
tf = tf + f154(1)
tf = tf + f155(1)
tf = tf + f156(1)
tf = tf + f157(1)
tf = tf + f158(1)
tf = tf + f159(1)
tf = tf + f160(1)
tf = tf + f161(1)
tf = tf + f162(1)
tf = tf + f163(1)
tf = tf + f164(1)
tf = tf + f165(1)
tf = tf + f166(1)
tf = tf + f167(1)
tf = tf + f168(1)
tf = tf + f169(1)
tf = tf + f170(1)
tf = tf + f171(1)
tf = tf + f172(1)
tf = tf + f173(1)
tf = tf + f174(1)
tf = tf + f175(1)
tf = tf + f176(1)
tf = tf + f177(1)
tf = tf + f178(1)
tf = tf + f179(1)
tf = tf + f180(1)
tf = tf + f181(1)
tf = tf + f182(1)
tf = tf + f183(1)
tf = tf + f184(1)
tf = tf + f185(1)
tf = tf + f186(1)
tf = tf + f187(1)
tf = tf + f188(1)
tf = tf + f189(1)
tf = tf + f190(1)
tf = tf + f191(1)
tf = tf + f192(1)
tf = tf + f193(1)
tf = tf + f194(1)
tf = tf + f195(1)
tf = tf + f196(1)
tf = tf + f197(1)
tf = tf + f198(1)
tf = tf + f199(1)
assert_eq(repr(tf), "20100")
var tl = 0
let l0 = |x| x * 0
let l1 = |x| x * 1
let l2 = |x| x * 2
let l3 = |x| x * 3
let l4 = |x| x * 4
let l5 = |x| x * 5
let l6 = |x| x * 6
let l7 = |x| x * 7
let l8 = |x| x * 8
let l9 = |x| x * 9
let l10 = |x| x * 10
let l11 = |x| x * 11
let l12 = |x| x * 12
let l13 = |x| x * 13
let l14 = |x| x * 14
let l15 = |x| x * 15
let l16 = |x| x * 16
let l17 = |x| x * 17
let l18 = |x| x * 18
let l19 = |x| x * 19
let l20 = |x| x * 20
let l21 = |x| x * 21
let l22 = |x| x * 22
let l23 = |x| x * 23
let l24 = |x| x * 24
let l25 = |x| x * 25
let l26 = |x| x * 26
let l27 = |x| x * 27
let l28 = |x| x * 28
let l29 = |x| x * 29
let l30 = |x| x * 30
let l31 = |x| x * 31
let l32 = |x| x * 32
let l33 = |x| x * 33
let l34 = |x| x * 34
let l35 = |x| x * 35
let l36 = |x| x * 36
let l37 = |x| x * 37
let l38 = |x| x * 38
let l39 = |x| x * 39
let l40 = |x| x * 40
let l41 = |x| x * 41
let l42 = |x| x * 42
let l43 = |x| x * 43
let l44 = |x| x * 44
let l45 = |x| x * 45
let l46 = |x| x * 46
let l47 = |x| x * 47
let l48 = |x| x * 48
let l49 = |x| x * 49
let l50 = |x| x * 50
let l51 = |x| x * 51
let l52 = |x| x * 52
let l53 = |x| x * 53
let l54 = |x| x * 54
let l55 = |x| x * 55
let l56 = |x| x * 56
let l57 = |x| x * 57
let l58 = |x| x * 58
let l59 = |x| x * 59
let l60 = |x| x * 60
let l61 = |x| x * 61
let l62 = |x| x * 62
let l63 = |x| x * 63
let l64 = |x| x * 64
let l65 = |x| x * 65
let l66 = |x| x * 66
let l67 = |x| x * 67
let l68 = |x| x * 68
let l69 = |x| x * 69
let l70 = |x| x * 70
let l71 = |x| x * 71
let l72 = |x| x * 72
let l73 = |x| x * 73
let l74 = |x| x * 74
let l75 = |x| x * 75
let l76 = |x| x * 76
let l77 = |x| x * 77
let l78 = |x| x * 78
let l79 = |x| x * 79
let l80 = |x| x * 80
let l81 = |x| x * 81
let l82 = |x| x * 82
let l83 = |x| x * 83
let l84 = |x| x * 84
let l85 = |x| x * 85
let l86 = |x| x * 86
let l87 = |x| x * 87
let l88 = |x| x * 88
let l89 = |x| x * 89
let l90 = |x| x * 90
let l91 = |x| x * 91
let l92 = |x| x * 92
let l93 = |x| x * 93
let l94 = |x| x * 94
let l95 = |x| x * 95
let l96 = |x| x * 96
let l97 = |x| x * 97
let l98 = |x| x * 98
let l99 = |x| x * 99
let l100 = |x| x * 100
let l101 = |x| x * 101
let l102 = |x| x * 102
let l103 = |x| x * 103
let l104 = |x| x * 104
let l105 = |x| x * 105
let l106 = |x| x * 106
let l107 = |x| x * 107
let l108 = |x| x * 108
let l109 = |x| x * 109
let l110 = |x| x * 110
let l111 = |x| x * 111
let l112 = |x| x * 112
let l113 = |x| x * 113
let l114 = |x| x * 114
let l115 = |x| x * 115
let l116 = |x| x * 116
let l117 = |x| x * 117
let l118 = |x| x * 118
let l119 = |x| x * 119
let l120 = |x| x * 120
let l121 = |x| x * 121
let l122 = |x| x * 122
let l123 = |x| x * 123
let l124 = |x| x * 124
let l125 = |x| x * 125
let l126 = |x| x * 126
let l127 = |x| x * 127
let l128 = |x| x * 128
let l129 = |x| x * 129
let l130 = |x| x * 130
let l131 = |x| x * 131
let l132 = |x| x * 132
let l133 = |x| x * 133
let l134 = |x| x * 134
let l135 = |x| x * 135
let l136 = |x| x * 136
let l137 = |x| x * 137
let l138 = |x| x * 138
let l139 = |x| x * 139
let l140 = |x| x * 140
let l141 = |x| x * 141
let l142 = |x| x * 142
let l143 = |x| x * 143
let l144 = |x| x * 144
let l145 = |x| x * 145
let l146 = |x| x * 146
let l147 = |x| x * 147
let l148 = |x| x * 148
let l149 = |x| x * 149
tl = tl + l0(2)
tl = tl + l1(2)
tl = tl + l2(2)
tl = tl + l3(2)
tl = tl + l4(2)
tl = tl + l5(2)
tl = tl + l6(2)
tl = tl + l7(2)
tl = tl + l8(2)
tl = tl + l9(2)
tl = tl + l10(2)
tl = tl + l11(2)
tl = tl + l12(2)
tl = tl + l13(2)
tl = tl + l14(2)
tl = tl + l15(2)
tl = tl + l16(2)
tl = tl + l17(2)
tl = tl + l18(2)
tl = tl + l19(2)
tl = tl + l20(2)
tl = tl + l21(2)
tl = tl + l22(2)
tl = tl + l23(2)
tl = tl + l24(2)
tl = tl + l25(2)
tl = tl + l26(2)
tl = tl + l27(2)
tl = tl + l28(2)
tl = tl + l29(2)
tl = tl + l30(2)
tl = tl + l31(2)
tl = tl + l32(2)
tl = tl + l33(2)
tl = tl + l34(2)
tl = tl + l35(2)
tl = tl + l36(2)
tl = tl + l37(2)
tl = tl + l38(2)
tl = tl + l39(2)
tl = tl + l40(2)
tl = tl + l41(2)
tl = tl + l42(2)
tl = tl + l43(2)
tl = tl + l44(2)
tl = tl + l45(2)
tl = tl + l46(2)
tl = tl + l47(2)
tl = tl + l48(2)
tl = tl + l49(2)
tl = tl + l50(2)
tl = tl + l51(2)
tl = tl + l52(2)
tl = tl + l53(2)
tl = tl + l54(2)
tl = tl + l55(2)
tl = tl + l56(2)
tl = tl + l57(2)
tl = tl + l58(2)
tl = tl + l59(2)
tl = tl + l60(2)
tl = tl + l61(2)
tl = tl + l62(2)
tl = tl + l63(2)
tl = tl + l64(2)
tl = tl + l65(2)
tl = tl + l66(2)
tl = tl + l67(2)
tl = tl + l68(2)
tl = tl + l69(2)
tl = tl + l70(2)
tl = tl + l71(2)
tl = tl + l72(2)
tl = tl + l73(2)
tl = tl + l74(2)
tl = tl + l75(2)
tl = tl + l76(2)
tl = tl + l77(2)
tl = tl + l78(2)
tl = tl + l79(2)
tl = tl + l80(2)
tl = tl + l81(2)
tl = tl + l82(2)
tl = tl + l83(2)
tl = tl + l84(2)
tl = tl + l85(2)
tl = tl + l86(2)
tl = tl + l87(2)
tl = tl + l88(2)
tl = tl + l89(2)
tl = tl + l90(2)
tl = tl + l91(2)
tl = tl + l92(2)
tl = tl + l93(2)
tl = tl + l94(2)
tl = tl + l95(2)
tl = tl + l96(2)
tl = tl + l97(2)
tl = tl + l98(2)
tl = tl + l99(2)
tl = tl + l100(2)
tl = tl + l101(2)
tl = tl + l102(2)
tl = tl + l103(2)
tl = tl + l104(2)
tl = tl + l105(2)
tl = tl + l106(2)
tl = tl + l107(2)
tl = tl + l108(2)
tl = tl + l109(2)
tl = tl + l110(2)
tl = tl + l111(2)
tl = tl + l112(2)
tl = tl + l113(2)
tl = tl + l114(2)
tl = tl + l115(2)
tl = tl + l116(2)
tl = tl + l117(2)
tl = tl + l118(2)
tl = tl + l119(2)
tl = tl + l120(2)
tl = tl + l121(2)
tl = tl + l122(2)
tl = tl + l123(2)
tl = tl + l124(2)
tl = tl + l125(2)
tl = tl + l126(2)
tl = tl + l127(2)
tl = tl + l128(2)
tl = tl + l129(2)
tl = tl + l130(2)
tl = tl + l131(2)
tl = tl + l132(2)
tl = tl + l133(2)
tl = tl + l134(2)
tl = tl + l135(2)
tl = tl + l136(2)
tl = tl + l137(2)
tl = tl + l138(2)
tl = tl + l139(2)
tl = tl + l140(2)
tl = tl + l141(2)
tl = tl + l142(2)
tl = tl + l143(2)
tl = tl + l144(2)
tl = tl + l145(2)
tl = tl + l146(2)
tl = tl + l147(2)
tl = tl + l148(2)
tl = tl + l149(2)
assert_eq(repr(tl), "22350")
fn make() {
    let c0 = 0
    let c1 = 1
    let c2 = 2
    let c3 = 3
    let c4 = 4
    let c5 = 5
    let c6 = 6
    let c7 = 7
    let c8 = 8
    let c9 = 9
    let c10 = 10
    let c11 = 11
    let c12 = 12
    let c13 = 13
    let c14 = 14
    let c15 = 15
    let c16 = 16
    let c17 = 17
    let c18 = 18
    let c19 = 19
    let c20 = 20
    let c21 = 21
    let c22 = 22
    let c23 = 23
    let c24 = 24
    let c25 = 25
    let c26 = 26
    let c27 = 27
    let c28 = 28
    let c29 = 29
    let c30 = 30
    let c31 = 31
    let c32 = 32
    let c33 = 33
    let c34 = 34
    let c35 = 35
    let c36 = 36
    let c37 = 37
    let c38 = 38
    let c39 = 39
    return || c0 + c1 + c2 + c3 + c4 + c5 + c6 + c7 + c8 + c9 + c10 + c11 + c12 + c13 + c14 + c15 + c16 + c17 + c18 + c19 + c20 + c21 + c22 + c23 + c24 + c25 + c26 + c27 + c28 + c29 + c30 + c31 + c32 + c33 + c34 + c35 + c36 + c37 + c38 + c39
}
assert_eq(repr(make()()), "780")
struct Wide { f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15, f16, f17, f18, f19, f20, f21, f22, f23, f24, f25, f26, f27, f28, f29, f30, f31, f32, f33, f34, f35, f36, f37, f38, f39, f40, f41, f42, f43, f44, f45, f46, f47, f48, f49, f50, f51, f52, f53, f54, f55, f56, f57, f58, f59, f60, f61, f62, f63, f64, f65, f66, f67, f68, f69, f70, f71, f72, f73, f74, f75, f76, f77, f78, f79 }
let w = Wide { f0: 0, f1: 1, f2: 2, f3: 3, f4: 4, f5: 5, f6: 6, f7: 7, f8: 8, f9: 9, f10: 10, f11: 11, f12: 12, f13: 13, f14: 14, f15: 15, f16: 16, f17: 17, f18: 18, f19: 19, f20: 20, f21: 21, f22: 22, f23: 23, f24: 24, f25: 25, f26: 26, f27: 27, f28: 28, f29: 29, f30: 30, f31: 31, f32: 32, f33: 33, f34: 34, f35: 35, f36: 36, f37: 37, f38: 38, f39: 39, f40: 40, f41: 41, f42: 42, f43: 43, f44: 44, f45: 45, f46: 46, f47: 47, f48: 48, f49: 49, f50: 50, f51: 51, f52: 52, f53: 53, f54: 54, f55: 55, f56: 56, f57: 57, f58: 58, f59: 59, f60: 60, f61: 61, f62: 62, f63: 63, f64: 64, f65: 65, f66: 66, f67: 67, f68: 68, f69: 69, f70: 70, f71: 71, f72: 72, f73: 73, f74: 74, f75: 75, f76: 76, f77: 77, f78: 78, f79: 79 }
assert_eq(repr(w.f0 + w.f79 + w.f40), "119")
enum Many { V0, V1, V2, V3, V4, V5, V6, V7, V8, V9, V10, V11, V12, V13, V14, V15, V16, V17, V18, V19, V20, V21, V22, V23, V24, V25, V26, V27, V28, V29, V30, V31, V32, V33, V34, V35, V36, V37, V38, V39, V40, V41, V42, V43, V44, V45, V46, V47, V48, V49, V50, V51, V52, V53, V54, V55, V56, V57, V58, V59, V60, V61, V62, V63, V64, V65, V66, V67, V68, V69, V70, V71, V72, V73, V74, V75, V76, V77, V78, V79 }
assert_eq(repr(Many::V79), "Many::V79")
assert_eq(repr(Many::V0 == Many::V0), "true")
struct S0 { tag }
struct S1 { tag }
struct S2 { tag }
struct S3 { tag }
struct S4 { tag }
struct S5 { tag }
struct S6 { tag }
struct S7 { tag }
struct S8 { tag }
struct S9 { tag }
struct S10 { tag }
struct S11 { tag }
struct S12 { tag }
struct S13 { tag }
struct S14 { tag }
struct S15 { tag }
struct S16 { tag }
struct S17 { tag }
struct S18 { tag }
struct S19 { tag }
struct S20 { tag }
struct S21 { tag }
struct S22 { tag }
struct S23 { tag }
struct S24 { tag }
struct S25 { tag }
struct S26 { tag }
struct S27 { tag }
struct S28 { tag }
struct S29 { tag }
var st = 0
st = st + S0 { tag: 0 }.tag
st = st + S1 { tag: 1 }.tag
st = st + S2 { tag: 2 }.tag
st = st + S3 { tag: 3 }.tag
st = st + S4 { tag: 4 }.tag
st = st + S5 { tag: 5 }.tag
st = st + S6 { tag: 6 }.tag
st = st + S7 { tag: 7 }.tag
st = st + S8 { tag: 8 }.tag
st = st + S9 { tag: 9 }.tag
st = st + S10 { tag: 10 }.tag
st = st + S11 { tag: 11 }.tag
st = st + S12 { tag: 12 }.tag
st = st + S13 { tag: 13 }.tag
st = st + S14 { tag: 14 }.tag
st = st + S15 { tag: 15 }.tag
st = st + S16 { tag: 16 }.tag
st = st + S17 { tag: 17 }.tag
st = st + S18 { tag: 18 }.tag
st = st + S19 { tag: 19 }.tag
st = st + S20 { tag: 20 }.tag
st = st + S21 { tag: 21 }.tag
st = st + S22 { tag: 22 }.tag
st = st + S23 { tag: 23 }.tag
st = st + S24 { tag: 24 }.tag
st = st + S25 { tag: 25 }.tag
st = st + S26 { tag: 26 }.tag
st = st + S27 { tag: 27 }.tag
st = st + S28 { tag: 28 }.tag
st = st + S29 { tag: 29 }.tag
assert_eq(repr(st), "435")
class K0 {
    v = 0
    fn get(self) { return self.v }
}
class K1 {
    v = 1
    fn get(self) { return self.v }
}
class K2 {
    v = 2
    fn get(self) { return self.v }
}
class K3 {
    v = 3
    fn get(self) { return self.v }
}
class K4 {
    v = 4
    fn get(self) { return self.v }
}
class K5 {
    v = 5
    fn get(self) { return self.v }
}
class K6 {
    v = 6
    fn get(self) { return self.v }
}
class K7 {
    v = 7
    fn get(self) { return self.v }
}
class K8 {
    v = 8
    fn get(self) { return self.v }
}
class K9 {
    v = 9
    fn get(self) { return self.v }
}
class K10 {
    v = 10
    fn get(self) { return self.v }
}
class K11 {
    v = 11
    fn get(self) { return self.v }
}
class K12 {
    v = 12
    fn get(self) { return self.v }
}
class K13 {
    v = 13
    fn get(self) { return self.v }
}
class K14 {
    v = 14
    fn get(self) { return self.v }
}
class K15 {
    v = 15
    fn get(self) { return self.v }
}
class K16 {
    v = 16
    fn get(self) { return self.v }
}
class K17 {
    v = 17
    fn get(self) { return self.v }
}
class K18 {
    v = 18
    fn get(self) { return self.v }
}
class K19 {
    v = 19
    fn get(self) { return self.v }
}
var kt = 0
kt = kt + K0().get()
kt = kt + K1().get()
kt = kt + K2().get()
kt = kt + K3().get()
kt = kt + K4().get()
kt = kt + K5().get()
kt = kt + K6().get()
kt = kt + K7().get()
kt = kt + K8().get()
kt = kt + K9().get()
kt = kt + K10().get()
kt = kt + K11().get()
kt = kt + K12().get()
kt = kt + K13().get()
kt = kt + K14().get()
kt = kt + K15().get()
kt = kt + K16().get()
kt = kt + K17().get()
kt = kt + K18().get()
kt = kt + K19().get()
assert_eq(repr(kt), "190")
var words = []
words.push("w0")
words.push("w1")
words.push("w2")
words.push("w3")
words.push("w4")
words.push("w5")
words.push("w6")
words.push("w7")
words.push("w8")
words.push("w9")
words.push("w10")
words.push("w11")
words.push("w12")
words.push("w13")
words.push("w14")
words.push("w15")
words.push("w16")
words.push("w17")
words.push("w18")
words.push("w19")
words.push("w20")
words.push("w21")
words.push("w22")
words.push("w23")
words.push("w24")
words.push("w25")
words.push("w26")
words.push("w27")
words.push("w28")
words.push("w29")
words.push("w30")
words.push("w31")
words.push("w32")
words.push("w33")
words.push("w34")
words.push("w35")
words.push("w36")
words.push("w37")
words.push("w38")
words.push("w39")
words.push("w40")
words.push("w41")
words.push("w42")
words.push("w43")
words.push("w44")
words.push("w45")
words.push("w46")
words.push("w47")
words.push("w48")
words.push("w49")
words.push("w50")
words.push("w51")
words.push("w52")
words.push("w53")
words.push("w54")
words.push("w55")
words.push("w56")
words.push("w57")
words.push("w58")
words.push("w59")
words.push("w60")
words.push("w61")
words.push("w62")
words.push("w63")
words.push("w64")
words.push("w65")
words.push("w66")
words.push("w67")
words.push("w68")
words.push("w69")
words.push("w70")
words.push("w71")
words.push("w72")
words.push("w73")
words.push("w74")
words.push("w75")
words.push("w76")
words.push("w77")
words.push("w78")
words.push("w79")
words.push("w80")
words.push("w81")
words.push("w82")
words.push("w83")
words.push("w84")
words.push("w85")
words.push("w86")
words.push("w87")
words.push("w88")
words.push("w89")
words.push("w90")
words.push("w91")
words.push("w92")
words.push("w93")
words.push("w94")
words.push("w95")
words.push("w96")
words.push("w97")
words.push("w98")
words.push("w99")
words.push("w100")
words.push("w101")
words.push("w102")
words.push("w103")
words.push("w104")
words.push("w105")
words.push("w106")
words.push("w107")
words.push("w108")
words.push("w109")
words.push("w110")
words.push("w111")
words.push("w112")
words.push("w113")
words.push("w114")
words.push("w115")
words.push("w116")
words.push("w117")
words.push("w118")
words.push("w119")
words.push("w120")
words.push("w121")
words.push("w122")
words.push("w123")
words.push("w124")
words.push("w125")
words.push("w126")
words.push("w127")
words.push("w128")
words.push("w129")
words.push("w130")
words.push("w131")
words.push("w132")
words.push("w133")
words.push("w134")
words.push("w135")
words.push("w136")
words.push("w137")
words.push("w138")
words.push("w139")
words.push("w140")
words.push("w141")
words.push("w142")
words.push("w143")
words.push("w144")
words.push("w145")
words.push("w146")
words.push("w147")
words.push("w148")
words.push("w149")
words.push("w150")
words.push("w151")
words.push("w152")
words.push("w153")
words.push("w154")
words.push("w155")
words.push("w156")
words.push("w157")
words.push("w158")
words.push("w159")
words.push("w160")
words.push("w161")
words.push("w162")
words.push("w163")
words.push("w164")
words.push("w165")
words.push("w166")
words.push("w167")
words.push("w168")
words.push("w169")
words.push("w170")
words.push("w171")
words.push("w172")
words.push("w173")
words.push("w174")
words.push("w175")
words.push("w176")
words.push("w177")
words.push("w178")
words.push("w179")
words.push("w180")
words.push("w181")
words.push("w182")
words.push("w183")
words.push("w184")
words.push("w185")
words.push("w186")
words.push("w187")
words.push("w188")
words.push("w189")
words.push("w190")
words.push("w191")
words.push("w192")
words.push("w193")
words.push("w194")
words.push("w195")
words.push("w196")
words.push("w197")
words.push("w198")
words.push("w199")
words.push("w200")
words.push("w201")
words.push("w202")
words.push("w203")
words.push("w204")
words.push("w205")
words.push("w206")
words.push("w207")
words.push("w208")
words.push("w209")
words.push("w210")
words.push("w211")
words.push("w212")
words.push("w213")
words.push("w214")
words.push("w215")
words.push("w216")
words.push("w217")
words.push("w218")
words.push("w219")
words.push("w220")
words.push("w221")
words.push("w222")
words.push("w223")
words.push("w224")
words.push("w225")
words.push("w226")
words.push("w227")
words.push("w228")
words.push("w229")
words.push("w230")
words.push("w231")
words.push("w232")
words.push("w233")
words.push("w234")
words.push("w235")
words.push("w236")
words.push("w237")
words.push("w238")
words.push("w239")
words.push("w240")
words.push("w241")
words.push("w242")
words.push("w243")
words.push("w244")
words.push("w245")
words.push("w246")
words.push("w247")
words.push("w248")
words.push("w249")
words.push("w250")
words.push("w251")
words.push("w252")
words.push("w253")
words.push("w254")
words.push("w255")
words.push("w256")
words.push("w257")
words.push("w258")
words.push("w259")
words.push("w260")
words.push("w261")
words.push("w262")
words.push("w263")
words.push("w264")
words.push("w265")
words.push("w266")
words.push("w267")
words.push("w268")
words.push("w269")
words.push("w270")
words.push("w271")
words.push("w272")
words.push("w273")
words.push("w274")
words.push("w275")
words.push("w276")
words.push("w277")
words.push("w278")
words.push("w279")
words.push("w280")
words.push("w281")
words.push("w282")
words.push("w283")
words.push("w284")
words.push("w285")
words.push("w286")
words.push("w287")
words.push("w288")
words.push("w289")
words.push("w290")
words.push("w291")
words.push("w292")
words.push("w293")
words.push("w294")
words.push("w295")
words.push("w296")
words.push("w297")
words.push("w298")
words.push("w299")
words.push("w300")
words.push("w301")
words.push("w302")
words.push("w303")
words.push("w304")
words.push("w305")
words.push("w306")
words.push("w307")
words.push("w308")
words.push("w309")
words.push("w310")
words.push("w311")
words.push("w312")
words.push("w313")
words.push("w314")
words.push("w315")
words.push("w316")
words.push("w317")
words.push("w318")
words.push("w319")
words.push("w320")
words.push("w321")
words.push("w322")
words.push("w323")
words.push("w324")
words.push("w325")
words.push("w326")
words.push("w327")
words.push("w328")
words.push("w329")
words.push("w330")
words.push("w331")
words.push("w332")
words.push("w333")
words.push("w334")
words.push("w335")
words.push("w336")
words.push("w337")
words.push("w338")
words.push("w339")
words.push("w340")
words.push("w341")
words.push("w342")
words.push("w343")
words.push("w344")
words.push("w345")
words.push("w346")
words.push("w347")
words.push("w348")
words.push("w349")
words.push("w350")
words.push("w351")
words.push("w352")
words.push("w353")
words.push("w354")
words.push("w355")
words.push("w356")
words.push("w357")
words.push("w358")
words.push("w359")
words.push("w360")
words.push("w361")
words.push("w362")
words.push("w363")
words.push("w364")
words.push("w365")
words.push("w366")
words.push("w367")
words.push("w368")
words.push("w369")
words.push("w370")
words.push("w371")
words.push("w372")
words.push("w373")
words.push("w374")
words.push("w375")
words.push("w376")
words.push("w377")
words.push("w378")
words.push("w379")
words.push("w380")
words.push("w381")
words.push("w382")
words.push("w383")
words.push("w384")
words.push("w385")
words.push("w386")
words.push("w387")
words.push("w388")
words.push("w389")
words.push("w390")
words.push("w391")
words.push("w392")
words.push("w393")
words.push("w394")
words.push("w395")
words.push("w396")
words.push("w397")
words.push("w398")
words.push("w399")
words.push("w400")
words.push("w401")
words.push("w402")
words.push("w403")
words.push("w404")
words.push("w405")
words.push("w406")
words.push("w407")
words.push("w408")
words.push("w409")
words.push("w410")
words.push("w411")
words.push("w412")
words.push("w413")
words.push("w414")
words.push("w415")
words.push("w416")
words.push("w417")
words.push("w418")
words.push("w419")
words.push("w420")
words.push("w421")
words.push("w422")
words.push("w423")
words.push("w424")
words.push("w425")
words.push("w426")
words.push("w427")
words.push("w428")
words.push("w429")
words.push("w430")
words.push("w431")
words.push("w432")
words.push("w433")
words.push("w434")
words.push("w435")
words.push("w436")
words.push("w437")
words.push("w438")
words.push("w439")
words.push("w440")
words.push("w441")
words.push("w442")
words.push("w443")
words.push("w444")
words.push("w445")
words.push("w446")
words.push("w447")
words.push("w448")
words.push("w449")
words.push("w450")
words.push("w451")
words.push("w452")
words.push("w453")
words.push("w454")
words.push("w455")
words.push("w456")
words.push("w457")
words.push("w458")
words.push("w459")
words.push("w460")
words.push("w461")
words.push("w462")
words.push("w463")
words.push("w464")
words.push("w465")
words.push("w466")
words.push("w467")
words.push("w468")
words.push("w469")
words.push("w470")
words.push("w471")
words.push("w472")
words.push("w473")
words.push("w474")
words.push("w475")
words.push("w476")
words.push("w477")
words.push("w478")
words.push("w479")
words.push("w480")
words.push("w481")
words.push("w482")
words.push("w483")
words.push("w484")
words.push("w485")
words.push("w486")
words.push("w487")
words.push("w488")
words.push("w489")
words.push("w490")
words.push("w491")
words.push("w492")
words.push("w493")
words.push("w494")
words.push("w495")
words.push("w496")
words.push("w497")
words.push("w498")
words.push("w499")
assert_eq(repr(words.len()), "500")
assert_eq(repr(words[499]), "w499")
fn spills() {
    var s = ""
    s = s + "ab".upper() + str(0).len().to_str()
    s = s + "ab".upper() + str(1).len().to_str()
    s = s + "ab".upper() + str(2).len().to_str()
    s = s + "ab".upper() + str(3).len().to_str()
    s = s + "ab".upper() + str(4).len().to_str()
    s = s + "ab".upper() + str(5).len().to_str()
    s = s + "ab".upper() + str(6).len().to_str()
    s = s + "ab".upper() + str(7).len().to_str()
    s = s + "ab".upper() + str(8).len().to_str()
    s = s + "ab".upper() + str(9).len().to_str()
    s = s + "ab".upper() + str(10).len().to_str()
    s = s + "ab".upper() + str(11).len().to_str()
    s = s + "ab".upper() + str(12).len().to_str()
    s = s + "ab".upper() + str(13).len().to_str()
    s = s + "ab".upper() + str(14).len().to_str()
    s = s + "ab".upper() + str(15).len().to_str()
    s = s + "ab".upper() + str(16).len().to_str()
    s = s + "ab".upper() + str(17).len().to_str()
    s = s + "ab".upper() + str(18).len().to_str()
    s = s + "ab".upper() + str(19).len().to_str()
    s = s + "ab".upper() + str(20).len().to_str()
    s = s + "ab".upper() + str(21).len().to_str()
    s = s + "ab".upper() + str(22).len().to_str()
    s = s + "ab".upper() + str(23).len().to_str()
    s = s + "ab".upper() + str(24).len().to_str()
    s = s + "ab".upper() + str(25).len().to_str()
    s = s + "ab".upper() + str(26).len().to_str()
    s = s + "ab".upper() + str(27).len().to_str()
    s = s + "ab".upper() + str(28).len().to_str()
    s = s + "ab".upper() + str(29).len().to_str()
    s = s + "ab".upper() + str(30).len().to_str()
    s = s + "ab".upper() + str(31).len().to_str()
    s = s + "ab".upper() + str(32).len().to_str()
    s = s + "ab".upper() + str(33).len().to_str()
    s = s + "ab".upper() + str(34).len().to_str()
    s = s + "ab".upper() + str(35).len().to_str()
    s = s + "ab".upper() + str(36).len().to_str()
    s = s + "ab".upper() + str(37).len().to_str()
    s = s + "ab".upper() + str(38).len().to_str()
    s = s + "ab".upper() + str(39).len().to_str()
    s = s + "ab".upper() + str(40).len().to_str()
    s = s + "ab".upper() + str(41).len().to_str()
    s = s + "ab".upper() + str(42).len().to_str()
    s = s + "ab".upper() + str(43).len().to_str()
    s = s + "ab".upper() + str(44).len().to_str()
    s = s + "ab".upper() + str(45).len().to_str()
    s = s + "ab".upper() + str(46).len().to_str()
    s = s + "ab".upper() + str(47).len().to_str()
    s = s + "ab".upper() + str(48).len().to_str()
    s = s + "ab".upper() + str(49).len().to_str()
    s = s + "ab".upper() + str(50).len().to_str()
    s = s + "ab".upper() + str(51).len().to_str()
    s = s + "ab".upper() + str(52).len().to_str()
    s = s + "ab".upper() + str(53).len().to_str()
    s = s + "ab".upper() + str(54).len().to_str()
    s = s + "ab".upper() + str(55).len().to_str()
    s = s + "ab".upper() + str(56).len().to_str()
    s = s + "ab".upper() + str(57).len().to_str()
    s = s + "ab".upper() + str(58).len().to_str()
    s = s + "ab".upper() + str(59).len().to_str()
    s = s + "ab".upper() + str(60).len().to_str()
    s = s + "ab".upper() + str(61).len().to_str()
    s = s + "ab".upper() + str(62).len().to_str()
    s = s + "ab".upper() + str(63).len().to_str()
    s = s + "ab".upper() + str(64).len().to_str()
    s = s + "ab".upper() + str(65).len().to_str()
    s = s + "ab".upper() + str(66).len().to_str()
    s = s + "ab".upper() + str(67).len().to_str()
    s = s + "ab".upper() + str(68).len().to_str()
    s = s + "ab".upper() + str(69).len().to_str()
    s = s + "ab".upper() + str(70).len().to_str()
    s = s + "ab".upper() + str(71).len().to_str()
    s = s + "ab".upper() + str(72).len().to_str()
    s = s + "ab".upper() + str(73).len().to_str()
    s = s + "ab".upper() + str(74).len().to_str()
    s = s + "ab".upper() + str(75).len().to_str()
    s = s + "ab".upper() + str(76).len().to_str()
    s = s + "ab".upper() + str(77).len().to_str()
    s = s + "ab".upper() + str(78).len().to_str()
    s = s + "ab".upper() + str(79).len().to_str()
    s = s + "ab".upper() + str(80).len().to_str()
    s = s + "ab".upper() + str(81).len().to_str()
    s = s + "ab".upper() + str(82).len().to_str()
    s = s + "ab".upper() + str(83).len().to_str()
    s = s + "ab".upper() + str(84).len().to_str()
    s = s + "ab".upper() + str(85).len().to_str()
    s = s + "ab".upper() + str(86).len().to_str()
    s = s + "ab".upper() + str(87).len().to_str()
    s = s + "ab".upper() + str(88).len().to_str()
    s = s + "ab".upper() + str(89).len().to_str()
    return s.len()
}
assert_eq(repr(spills()), "270")
assert_eq(repr(((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((1))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))), "1")
assert_eq(repr(1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1), "3000")
