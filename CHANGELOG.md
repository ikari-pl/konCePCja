# Changelog

## [6.16.0](https://github.com/ikari-pl/konCePCja/compare/v6.15.0...v6.16.0) (2027-01-01)


### Features

* **audio:** give disk sounds and tape hiss independent volume controls ([fb85bb4](https://github.com/ikari-pl/konCePCja/commit/fb85bb49b75249fadd354706342fda31fa822ec7))
* **audio:** give disk sounds and tape hiss independent volume controls ([5207bbc](https://github.com/ikari-pl/konCePCja/commit/5207bbc493b0f6e043ca5a3cb1d22e46fa00d398))
* **ipc:** report the Plus split registers (&6801-&6803) in regs asic ([dac1f1d](https://github.com/ikari-pl/konCePCja/commit/dac1f1d027f89b32fc749504a976dec78b15a618))


### Bug Fixes

* **asic:** show the pixels lost during Plus sprite RAM writes ([9d0bb8e](https://github.com/ikari-pl/konCePCja/commit/9d0bb8e5a0ca3f5e0c4be8778ab35baeab981fb9))
* **build:** omit the SDL input helper in UI-free debug builds ([5d25706](https://github.com/ikari-pl/konCePCja/commit/5d257067b233b38d8b1ee90e380f519719a1dced))
* **config:** allow moving the fallback path on return ([a0d70ae](https://github.com/ikari-pl/konCePCja/commit/a0d70ae0483a23c2cd96885771e41bf55ccd036e))
* **config:** keep Windows settings saves where the next start reads them ([6b5d44b](https://github.com/ikari-pl/konCePCja/commit/6b5d44be0d9265fbfaacdf8b40e1795e3bc992d5))
* **config:** recover a failed Silicon Disc copy and publish saves only on success ([ef375f7](https://github.com/ikari-pl/konCePCja/commit/ef375f79ad4d541f253e7472eca67f0e25e455c2))
* **config:** retry failed window layout copies before switching profiles ([9785fa0](https://github.com/ikari-pl/konCePCja/commit/9785fa070f480c5fdb0031952c3492ec17f92c17))
* **config:** save settings to the profile when the loaded file is read-only ([5907874](https://github.com/ikari-pl/konCePCja/commit/5907874de1dd34eb908d8ea690c98b2eb7630ea3))
* **config:** save settings to the profile when the loaded file is read-only ([0b6fc4a](https://github.com/ikari-pl/konCePCja/commit/0b6fc4a8007ecf5b6d8faf4aa6e69958017fe9bf))
* **connect:** cancel a pending connection when the frontend quits ([02da59d](https://github.com/ikari-pl/konCePCja/commit/02da59d5d5e21a86cbebbc68f18a13fced76e3af))
* **input:** aim the light gun at the displayed BASIC row ([deaa8bd](https://github.com/ikari-pl/konCePCja/commit/deaa8bda5336d5a6c916a7fda9384d9ff46e59bf))
* **input:** let "input gun move" aim without a window ([51d5e33](https://github.com/ikari-pl/konCePCja/commit/51d5e33cb5804fa8d07b9d9f56d6f9667eaa72c5))
* **input:** let "input gun move" aim without a window ([16ca606](https://github.com/ikari-pl/konCePCja/commit/16ca606fc5a28dbefac0cdd318b65db4f6870480))
* **input:** map gun aim from the top of the active raster (beads-1x7e) ([92c3170](https://github.com/ikari-pl/konCePCja/commit/92c31703cedd3ba91a24d74b15fa3c9dd5032553))
* **macos:** avoid identifying user files without a shipped list ([9e88e93](https://github.com/ikari-pl/konCePCja/commit/9e88e93dcaec2a455e87d89bf96d81cc3e2d6a24))
* **macos:** call the app konCePCja in the menu bar ([ce9fc1b](https://github.com/ikari-pl/konCePCja/commit/ce9fc1b6f69c7fe9d179ebbc9b52ce41c04751f4))
* **macos:** call the app konCePCja in the menu bar ([c50c704](https://github.com/ikari-pl/konCePCja/commit/c50c7041e6951634746f67d25c545ffe17e7d136))
* **macos:** check legacy paths against the manifest and test bundle restarts ([a9cc39c](https://github.com/ikari-pl/konCePCja/commit/a9cc39cc0f9d3439dc640fb12b4be309c8892483))
* **macos:** do not leave the user's files behind in folders the app ships ([cafc8a5](https://github.com/ikari-pl/konCePCja/commit/cafc8a5adfd51e4294c390ca4a8a5e0b44fe4fe1))
* **macos:** do not leave the user's files behind in folders the app ships ([d4175b9](https://github.com/ikari-pl/konCePCja/commit/d4175b940a174bd73eedc4a78e81721b239b656f))
* **macos:** leave ROM serialization to the settings change ([7935e03](https://github.com/ikari-pl/konCePCja/commit/7935e031cbc076f855c020be01d125a4e8029787))
* **macos:** protect configured ROMs and images left inside the app ([3192fc9](https://github.com/ikari-pl/konCePCja/commit/3192fc9709e03dc22b42f36fc02648b38c4571e3))
* **macos:** recognize signature files without hiding user folders ([bef6d56](https://github.com/ikari-pl/konCePCja/commit/bef6d563e1eb15cc8f24679d0d8c5fd06440861a))
* **macos:** remember unrelated bundle files when inspection cancels moves ([18e42bd](https://github.com/ikari-pl/konCePCja/commit/18e42bd9bf7ad73e30fac227f509777fc01f3c0b))
* **macos:** reserve writable bundle paths before the first device write ([2665e0b](https://github.com/ikari-pl/konCePCja/commit/2665e0b750dbf97ef830283e982588809b94b374))
* **macos:** verify source names before moving files on case-insensitive volumes ([288149c](https://github.com/ikari-pl/konCePCja/commit/288149cbfd2ff062c83d400e0ddb8274af184818))
* **review:** keep a bundle folder that another setting still uses ([8dce370](https://github.com/ikari-pl/konCePCja/commit/8dce370149d587b92af60583a0e0444d5873ba4e))
* **review:** never save the folder a session was started in ([97e944c](https://github.com/ikari-pl/konCePCja/commit/97e944ced01d118e8252c4fdffd4c507ee4ed156))
* **review:** play the sound at the pace the host achieves ([0ebcfaa](https://github.com/ikari-pl/konCePCja/commit/0ebcfaa0ded2351237f531e384c90117a7de7123))
* **review:** save the settings whole, and only where asked ([9e4923e](https://github.com/ikari-pl/konCePCja/commit/9e4923e5f6837b5a83d4050b343823fe2121e5cf))
* **review:** say in help input that headless gun aim is in screenshot pixels ([0c24a4f](https://github.com/ikari-pl/konCePCja/commit/0c24a4f513f00fb8b91a024451b21dc214c7486d))
* **snapshot:** restore four-bit sprite RAM and horizontal scroll on Plus ([31bfc22](https://github.com/ikari-pl/konCePCja/commit/31bfc22e5d018df7d9cad1767f044e6cee9772b8))
* **speed:** make the Speed setting change the pace of the machine ([3c74039](https://github.com/ikari-pl/konCePCja/commit/3c740392b8c9eebd6feccbf1dddc8816ca7bb6ca))
* **speed:** make the Speed setting change the pace of the machine ([8a37615](https://github.com/ikari-pl/konCePCja/commit/8a37615f8f0c0c42ece0a82191e72a1228ec52b9))
* **startup:** guard firmware probes and release only mouse-driven directions ([4b32edd](https://github.com/ikari-pl/konCePCja/commit/4b32eddec40585a77e3154331e78592ff92b252f))
* **startup:** print "No valid configuration file found" in one piece too ([cc6a686](https://github.com/ikari-pl/konCePCja/commit/cc6a686db5a571ba1413e2c7e1c5f6124827416b))
* **startup:** print the configuration file line in one piece ([05c3296](https://github.com/ikari-pl/konCePCja/commit/05c3296d129d468a7a614187b727da99483be522))
* synchronize IPC waits and debugger reads across frame and breakpoint transitions ([3b1c384](https://github.com/ikari-pl/konCePCja/commit/3b1c384a5c1e5e183dd548b44bda0f11137541fb))
* **tape:** discard stale line-in samples between recordings and builds (beads-ie19) ([bbaae14](https://github.com/ikari-pl/konCePCja/commit/bbaae1414577c205878fe6e0f892044b80794292))
* **tape:** drop stale line-in samples on stop, stream change and rebuild ([2a83e66](https://github.com/ikari-pl/konCePCja/commit/2a83e66d1e96204533f254dd86d351953f1bd905))
* **tape:** keep the line-out motor carrier at 19 kHz at every speed ([179fab9](https://github.com/ikari-pl/konCePCja/commit/179fab97269472287e9df789b6ec0a3347175679))
* **tape:** preserve CDT output and close live input on teardown or startup failure ([1375575](https://github.com/ikari-pl/konCePCja/commit/13755756b3f3b09f82dbd20e3bc7e72d9806bb6a))


### Performance

* **fast:** breakpoints keep the Fast tier ([cbf270c](https://github.com/ikari-pl/konCePCja/commit/cbf270cca0ef480dc6e1a03f456de660d082fe65))

## [6.15.0](https://github.com/ikari-pl/konCePCja/compare/v6.14.0...v6.15.0) (2026-12-30)


### Features

* **connect:** refresh Audio State and the tape scopes on the session thread ([18ebb74](https://github.com/ikari-pl/konCePCja/commit/18ebb742997e47dc117a0179ca0e6fd45428699f))
* **connect:** show remote PSG and tape scopes in DevTools ([7b64838](https://github.com/ikari-pl/konCePCja/commit/7b6483859d88e1bc12ee571f5de6dfb37fc017a5))
* **devtools:** show triggered PSG waveforms, level history and envelope phase ([a7c52e1](https://github.com/ikari-pl/konCePCja/commit/a7c52e1db5bf07155a5bd26ab0f0537f6f3e2054))
* **kcpc:** add bounded scope snapshots for observers and controllers ([259b4c5](https://github.com/ikari-pl/konCePCja/commit/259b4c5759af6da7bb90253d7554de63e6190820))
* **psg:** capture a bounded 1 MHz trace on demand across run tiers ([888c0e9](https://github.com/ikari-pl/konCePCja/commit/888c0e9e3c1f41c5fa3448e5b25cc82e14c71645))
* **ui:** Settings and the F1 menu can be dragged out of the main window ([67db38c](https://github.com/ikari-pl/konCePCja/commit/67db38c84d1763c1bbcbc7374fc3ce8a93174c0f))
* **ultra:** connect CoPyCat ports and physical drives to the emulated CPC ([ee02b9c](https://github.com/ikari-pl/konCePCja/commit/ee02b9c2d14e4b7b0f28e0716c1f7d1081b0bc71))
* **update:** publish complete releases and support AppImageUpdate ([9175010](https://github.com/ikari-pl/konCePCja/commit/9175010fd6bf6ffc889639994e0312e961ee5814))
* **windows:** ship per-user installers and offer signed WinSparkle updates ([4097ba2](https://github.com/ikari-pl/konCePCja/commit/4097ba294eed32fc5ec384ce0876c984a0f41583))


### Bug Fixes

* **audio:** channel B is mixed at 45 %, as the boards' resistors do ([313f11e](https://github.com/ikari-pl/konCePCja/commit/313f11e247fcf765ec006ba4a24acb08ffc06dc6))
* **connect:** clear the previous picture when the core changes ([7e85f6e](https://github.com/ikari-pl/konCePCja/commit/7e85f6e7eac10e570f9196fe1ae58ed22bf9bdc3))
* **connect:** explain when an older core lacks scope support ([3cb6b31](https://github.com/ikari-pl/konCePCja/commit/3cb6b315243203132ff1e1375cf2a28357e99e4d))
* **connect:** keep command errors separate from missing video ([a3aec60](https://github.com/ikari-pl/konCePCja/commit/a3aec60d6ed81f6bfa79e3164dcfde2382098dd2))
* **connect:** refresh pause and controller state after dropped events ([5ac0bb1](https://github.com/ikari-pl/konCePCja/commit/5ac0bb178eb1957c2f0e4846cd6fe10dcc7c0c42))
* **connect:** the picture and the reason there is none change in one step ([49cf94e](https://github.com/ikari-pl/konCePCja/commit/49cf94ea77baaa300881784a2acb596eee1bacf5))
* **host:** guard register editing and quit checks during IPC activity ([013c526](https://github.com/ikari-pl/konCePCja/commit/013c52663e9fdeabd6b42ee314fb031256cd3b9f))
* **ipc:** use coherent CPU and banking state in reply trailers ([d09b38a](https://github.com/ikari-pl/konCePCja/commit/d09b38ab31de699922969f705ed9cdca202d751c))
* **macos:** preserve a pending Sparkle offer during background checks ([1c5680b](https://github.com/ikari-pl/konCePCja/commit/1c5680ba2a6e493ded4b58e81a799205a0f39e10))
* **memory:** the Plus sound DMA reads RAM, not a ROM paged over its list ([5620479](https://github.com/ikari-pl/konCePCja/commit/5620479332817f39abd1f927d03d2e9f5db4170f))
* **packaging:** keep writable paths per user and test profile relaunches ([be9d012](https://github.com/ikari-pl/konCePCja/commit/be9d01257d669493015da3743eafd0de467f3a07))
* **packaging:** protect user data across updates and verify second launch ([06ffaa5](https://github.com/ikari-pl/konCePCja/commit/06ffaa549ae562f1b1844dd0f703ad53e45e3273))
* **plotter:** warn when the page drops drawing commands ([9054d22](https://github.com/ikari-pl/konCePCja/commit/9054d22b44700882aff8ef96ad23f031697d9875))
* **tape:** publish matching scope samples and block position to the UI ([9522e86](https://github.com/ikari-pl/konCePCja/commit/9522e863dbd7d248f5ad3ec7b1dabba2eefd12c5))
* **telnet:** keep negotiation out of the CPC keyboard queue ([07534f7](https://github.com/ikari-pl/konCePCja/commit/07534f7394143a9eb4d88ab26baacbcfff9d36aa))
* **ui:** remove the border from the main menu bar only ([86f7704](https://github.com/ikari-pl/konCePCja/commit/86f7704b7639ba950fd26230ea9c904156dc51da))
* **ui:** softer window edges and field outlines ([3f2dc6d](https://github.com/ikari-pl/konCePCja/commit/3f2dc6db2738082eda5bd31b1a44204620c2c490))
* **ui:** stop local and remote tape counters at the final block ([d532839](https://github.com/ikari-pl/konCePCja/commit/d532839d96507d7d7ae3c9a76c64a9d1b2187e93))
* **update:** restore skipped releases and explain disabled checks ([4ccb9f3](https://github.com/ikari-pl/konCePCja/commit/4ccb9f393109383864a6ec2ea6e914ba351d41e3))
* **update:** wait for every platform download before announcing a release ([7652c10](https://github.com/ikari-pl/konCePCja/commit/7652c10c434c876c2eb1e824f2be9a7ce96ba471))
* **video:** a Plus sprite's Y is the CRTC frame line, not a monitor row ([8712f88](https://github.com/ikari-pl/konCePCja/commit/8712f88be16a18d7e855d6e94dc03ffa3b06e847))
* **video:** publish IPC repaints while the frame runner is idle ([4fe2a2c](https://github.com/ikari-pl/konCePCja/commit/4fe2a2c8ceed87b6bcf38c198b96bd3029aa79c9))
* **video:** SDL software styles follow the window's size ([939de10](https://github.com/ikari-pl/konCePCja/commit/939de10b068a8bb0fb03954ea8c78d2d052659ca))
* **windows:** cancel stalled WinHTTP checks on the request worker ([4c94c01](https://github.com/ikari-pl/konCePCja/commit/4c94c016434462c0ad6cbff5bc587f0c9c0e1dca))

## [6.14.0](https://github.com/ikari-pl/konCePCja/compare/v6.13.0...v6.14.0) (2026-12-26)


### Features

* **autotype:** know which keys a text leaves held ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **linux:** register the file types the menu entry opens ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **plotter:** answer the OA, OC, OE, OF, OO, OP and OW queries ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **sound:** sliders for the stereo width and for channel B's level ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ui:** a text size setting ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))


### Bug Fixes

* **asic:** print the DCSR the CPU reads in the interrupt dump ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **audio:** play the Digiblaster and the AmDrum on both sides ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **autotype:** bound the typing queue, and let a KCPC client clear it ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **autotype:** KONCPC_DELAY as an autocmd no longer hangs the machine ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **avi:** room for half a second of pictures while the disc is slow ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **cli:** refuse an --exit-after that is not a length ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **config:** -c with a missing file creates it, and its folder ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **config:** a second file leaves nothing of the first behind ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **config:** bound more keys and leave the live values alone in a save ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **config:** name folders in full in a new -c file ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **config:** refuse a value or a path that is not one line ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **config:** save to the file named with -c, also when it is new ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **connect:** apply the documented path rule to a frontend's screenshots ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **connect:** keep the old file until a window screenshot is written ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **connect:** report failed screenshots and refused actions ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **connect:** say when no core ever answered on the port ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **connect:** say why a link ended and which core answered ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **cpct-tap:** keep the old trace until the new one is whole ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **crtc:** follow the compendium on R3, R5 and type 2's line start ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **crtc:** restore a type 0 state late in a long adjust to the row it was in ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **crtc:** restore a type 3 state late in the adjust to the row it was in ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **crtc:** start the next frame right after loading a type 2 state in the adjust ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **crtc:** type 2 takes the new address when the adjust count wraps to R5 = 0 ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **debugger:** limit how deep and how long an expression can be ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **devtools:** draw and read less in the DevTools windows ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **devtools:** keep the first windows reachable with every renderer ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **devtools:** say why a step button is grey, and the keys that step ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **export:** keep the old PNG, SVG or trace until the new one is whole ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **fdc:** sector search, multi-track, SCAN and SENSE INTERRUPT as the chip does them ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ipc:** a lease left by an exception puts the run state back ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ipc:** a profile load leaves alone what the profile does not name ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ipc:** drop a main-thread request when every waiter has timed out ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ipc:** every command that takes a host path follows one rule, and refuses a path that leads out through ".." ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ipc:** find the symbol to delete in any case, as a lookup does ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ipc:** serial status reads the overrun bit where the card has it ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ipc:** serve several clients at once and answer truthfully ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **kcpc:** a change that throws leaves a running machine running ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **kcpc:** announce every loaded snapshot with EVT_RESET ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **kcpc:** release the keys a text really holds down ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **kcpc:** stop promptly, survive a failed request, release typed keys ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **m4:** a write that does not reach the disk is an error ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **m4:** answer an error when a sector does not reach the disk ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **m4:** on Windows, delete temporary files and bind a port alone ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **m4:** short error texts, and no helper programs for |NETSTAT ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **m4:** show file names on the web page as plain text ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **macos:** keep App Nap off while the emulator runs ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **macos:** remove an invalid key from Info.plist ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **media:** a refused cartridge announces no change ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **media:** limit what an archive entry and a KryoFlux stream expand to ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **mouse:** share the host mice's counters through atomics ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **net:** let the system pick a port when a range is taken ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **paste:** free the clipboard text ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **pause:** a lease held for a moment is not a pause ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **plotter:** long moves and long labels are drawn to their end ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **plotter:** the OS query shows that an error is waiting ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **plus:** follow the ASIC's PPI, the PSG's chip select and unmapped reads ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **profile:** let a profile saved over a built-in be deleted ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **record:** a failed AVI never repairs a file that took its name ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **record:** free the GIF an aborted recording leaves ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **rs232:** status bits, receive rate and clock mode of the serial card ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **serial:** limit how much a TCP connection reads ahead ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **serial:** remove the Null Modem option ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **settings:** Cancel puts back what the machine was really built with, also after a failed rebuild ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **settings:** say when there is no configuration file to save to ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **shaders:** keep the bytecode of a format that was not compiled ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **silicon-disc:** refuse a file of another version ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **snapshot:** save the first line of the vertical adjust as one of its lines ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **sound:** end the drive and tape noises with the machine that made them ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **sound:** stop the drive and tape noises when they should stop ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **symbiface:** a software reset leaves the ATA registers as a real one does ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **symbols:** export the labels of a source, spelt as written ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **tape:** zero counts, pulse remainders, jumps and calls in CDT files ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ui:** build both menu bars and the command palette from one set of tables ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ui:** do not save unfinished Settings edits when a file is loaded ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ui:** leave the load hint out where it would cover the drives ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ui:** read the state slots when the pause menu opens, not per frame ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ui:** save the Recent list when Settings closes by Cancel ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **ui:** Settings Cancel keeps what a client set, and a failed Save is said ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **video:** blank what a short frame leaves and roll without VSYNC ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **video:** draw the UI at the display's scale in the SDL_Renderer styles ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **video:** free the save-state thumbnails on every video restart ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **video:** keep the phosphor mask's cell size on dense displays ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **video:** whole picture, display pixels and vsync in every style; Advanced Scale2x now draws as Scale2x ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **z80:** end a batch step inside a long DD/FD chain ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **z80:** hold interrupts off through a long prefix chain in the Fast tier ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))


### Performance

* **pacing:** sleep to the frame deadline on a pacing thread ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **video:** copy a finished frame instead of blending it ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))
* **z80:** keep the prefix chain out of the batch step ([c2204de](https://github.com/ikari-pl/konCePCja/commit/c2204de949747c8df7bbac431f77bb27dd64e464))

## [6.13.0](https://github.com/ikari-pl/konCePCja/compare/v6.12.0...v6.13.0) (2026-12-26)


### Features

* **macos:** Applications shortcut and a guiding background in the disk image ([5de8e22](https://github.com/ikari-pl/konCePCja/commit/5de8e2257583bc1a1f2024f04e9a181961aaf0da))
* **macos:** Applications shortcut and a guiding background in the disk image ([93c5e57](https://github.com/ikari-pl/konCePCja/commit/93c5e57379e027edf3d7e48153b52d9c038c2436))


### Bug Fixes

* **asic:** clear the registers with a power-on reset at a reset ([2b64daf](https://github.com/ikari-pl/konCePCja/commit/2b64dafb3a235facc86af110d967e90128921106))
* **asic:** compare the raster interrupt and split with VC and RC ([018891d](https://github.com/ikari-pl/konCePCja/commit/018891d94bce9a4b578895fb642ac239860825f6))
* **asic:** draw classic inks at the ASIC's levels and read them back ([7631c36](https://github.com/ikari-pl/konCePCja/commit/7631c36b8582e20e38949a3e83e3dd0872d2a5aa))
* **asic:** keep the register page visible when the ASIC is locked again ([be36d0d](https://github.com/ikari-pl/konCePCja/commit/be36d0dee1d5745686a0c01e7370de0f7559d7c1))
* **asic:** treat the 52-line interrupt as the ASIC's raster source ([80c6193](https://github.com/ikari-pl/konCePCja/commit/80c61933969aa6553b9f3a7373e2bdd797d02ce5))
* **asm:** build the opcode table before a label is looked for ([f22413c](https://github.com/ikari-pl/konCePCja/commit/f22413c939e8d5cb4799eb6a6b9dc4706db3ddda))
* **asm:** Format keeps the colon of a label alone on its line ([1498730](https://github.com/ikari-pl/konCePCja/commit/1498730d744284008fcd8b3e25837fbcb43554e6))
* **audio:** never let the AY stream play alone on the device ([be86cfe](https://github.com/ikari-pl/konCePCja/commit/be86cfe9e34bd4ffa53ad7d3a1a44e8dd5e89ba8))
* **audio:** patch the SDL heap overflow in every build of the bundled SDL ([9f7c8f0](https://github.com/ikari-pl/konCePCja/commit/9f7c8f000a0145e1cd241389210f4a3de5aba858))
* **bench:** keep what a Speed Test sample prints out of the capture file ([be41242](https://github.com/ikari-pl/konCePCja/commit/be4124235793d63769fa41207ac2bdf6f604f39c))
* **bench:** say so while the Speed Test waits to start ([cb76e39](https://github.com/ikari-pl/konCePCja/commit/cb76e39aa33988f3738f456e9d251c268bf8d0a2))
* **bench:** the Speed Test waits while the CPU waits for the M4 ([88cc3a1](https://github.com/ikari-pl/konCePCja/commit/88cc3a130fa3863e235e726a0e7827c108291232))
* **boot:** start the KCPC and M4 servers once the board runs ([1baee9d](https://github.com/ikari-pl/konCePCja/commit/1baee9dbcea41ffc0f1d9125838b54d65b898541))
* **bridge:** let a disc write or FORMAT go on under the Speed Test ([10b288a](https://github.com/ikari-pl/konCePCja/commit/10b288a4f640607cf58a4b1421a40fb467f88371))
* **bridge:** the Speed Test leaves the line-in to the program ([76a88b4](https://github.com/ikari-pl/konCePCja/commit/76a88b45a1fb20a544283c1505b941dcfb1bf421))
* **bridge:** unplug the hard discs for a Speed Test sample again ([59f3cb5](https://github.com/ikari-pl/konCePCja/commit/59f3cb51e98a7f10a4fb2a56836196dc5b7d4b30))
* **build:** build without the UI again ([ee38a14](https://github.com/ikari-pl/konCePCja/commit/ee38a14b5be664c97f23a941a791ffdc9fa3dba6))
* **build:** drop an unused variable from the disassembly window ([8fa6581](https://github.com/ikari-pl/konCePCja/commit/8fa6581ce8aeb38a3ec8ab760d30a7287cbab033))
* **build:** let Clang's undefined-behaviour check pass Dear ImGui's tables ([28447cf](https://github.com/ikari-pl/konCePCja/commit/28447cf27e967f151fc5c23011e525619649fdc7))
* **cartridge:** keep the outgoing image until the next load ([d32a0c0](https://github.com/ikari-pl/konCePCja/commit/d32a0c04001ab3ed12eb5339b8e8a341297ad398))
* **config:** an m4_rom_slot that is no ROM slot reads as the default ([6757d28](https://github.com/ikari-pl/konCePCja/commit/6757d28ce98a65ca1ec09f1692946647d6fed489))
* **config:** do not save the RAM raised for a model of one run ([77407fa](https://github.com/ikari-pl/konCePCja/commit/77407faef1af413ed67e3a8f3e55944ad99837cd))
* **config:** keep '#' and '=' in values, and the old file when a save fails ([5409af7](https://github.com/ikari-pl/konCePCja/commit/5409af7f37de13a3251f23da4903b9468e62f6fd))
* **config:** know the program's folder by any of its names ([f0e8928](https://github.com/ikari-pl/konCePCja/commit/f0e892819090c2b9146590134609127915c5dc5c))
* **config:** quote a saved value that starts with '#' ([6d88f8f](https://github.com/ikari-pl/konCePCja/commit/6d88f8f13072771950505977ef2ae677cef4c85b))
* **config:** start every t_CPC setting from a known value ([5393635](https://github.com/ikari-pl/konCePCja/commit/53936353ea844b722e37a563ead8a0d7714bb083))
* **crtc:** do not look at R2 while HSYNC is running ([961b992](https://github.com/ikari-pl/konCePCja/commit/961b9927a2dd8078a30926da7f043a0494e62517))
* **crtc:** follow each type's rules at the counters' edges ([571682c](https://github.com/ikari-pl/konCePCja/commit/571682cdba9042061fc27097c8486edf8c66c972))
* **crtc:** give type 3 its register mirror and status registers ([ba45506](https://github.com/ikari-pl/konCePCja/commit/ba45506645e1ba3fc2aadb17564a525f93633422))
* **debug:** keep a plain breakpoint beside one with a pass count ([1d1324c](https://github.com/ikari-pl/konCePCja/commit/1d1324c38e1ac2096e9b4dcbeecaffd2ba28fd54))
* **devtools:** ask before formatting a flux disc too ([6db4953](https://github.com/ikari-pl/konCePCja/commit/6db4953ed417a68649cfe8efd5ff9f29e5168e0d))
* **devtools:** draw the ASIC window from a copy made between frames ([1f1d4ea](https://github.com/ikari-pl/konCePCja/commit/1f1d4ea6d78561877d2cb103c7b0a116ab90dfb8))
* **devtools:** format assembler lines by the assembler's own label rules ([11adef0](https://github.com/ikari-pl/konCePCja/commit/11adef0d7aac6bbb731320fe7df5d57af33bc864))
* **devtools:** let a preset replace the windows DevTools was hidden with ([7ad4faf](https://github.com/ikari-pl/konCePCja/commit/7ad4faf9db0d80e2bf17e823f540f06da26aaf71))
* **devtools:** read the Plus palette between two frames ([bd918a3](https://github.com/ikari-pl/konCePCja/commit/bd918a3cfcf30c20ab914e268cb82d0a99fc4c09))
* **devtools:** report a deleted file only when the drive took the change ([0d01562](https://github.com/ikari-pl/konCePCja/commit/0d01562ced14230242698769c03b51be6ccb5c3b))
* **disasm:** build the opcode maps once, whichever thread asks first ([af1886c](https://github.com/ikari-pl/konCePCja/commit/af1886cbddb9c3c0f3ef81b59e971f62f2744398))
* **disc:** count the sides of a DSK disc from its last side's number ([821eaec](https://github.com/ikari-pl/konCePCja/commit/821eaece396f6162b729f60bc19669c2076d1523))
* **fast:** a write behind the beam waits on a page just moved to ([7ec7c7c](https://github.com/ikari-pl/konCePCja/commit/7ec7c7c2319eed5e0550b9b5cc6eb3c728142225))
* **fast:** apply a write after the edges of its own microsecond ([959135a](https://github.com/ikari-pl/konCePCja/commit/959135a1ea3631f3bd84345962b32f05d0795ebc))
* **fast:** fetch a soft-scrolled character after an R1 or R9 write ([16748bd](https://github.com/ikari-pl/konCePCja/commit/16748bdfe6e1396d9e47419e53723537c159d641))
* **fast:** fetch the character under the beam when a frame leaves the batch ([d08af07](https://github.com/ikari-pl/konCePCja/commit/d08af0726bdc8647d7562c6bbf2265eead1d4238))
* **fast:** paint the char under the beam once when a frame leaves the batch ([6dd3a41](https://github.com/ikari-pl/konCePCja/commit/6dd3a41f3cc6a6442fa7f26217dc5f3a4e16d77b))
* **fdc:** grow a standard image only when all its tracks were checked ([51215d8](https://github.com/ikari-pl/konCePCja/commit/51215d855a0387c74bc9460be1b455b8ed685fa5))
* **fdc:** grow a standard image only when its tracks fit their blocks ([b25c648](https://github.com/ikari-pl/konCePCja/commit/b25c64821d7ec0ef306d06890cfd7dd0af948cbe))
* **gate-array:** take the screen mode where the monitor sync ends ([044b808](https://github.com/ikari-pl/konCePCja/commit/044b808ae0f7a6afa6f7788ada11bb1cfec49cba))
* **input:** aim the light gun at the docked picture ([85e0b08](https://github.com/ikari-pl/konCePCja/commit/85e0b0827b6465b36729542474022bbb19d78792))
* **input:** aim the light gun at the machine's frame, not the surface ([c68f67f](https://github.com/ikari-pl/konCePCja/commit/c68f67f79cafd65d0df8906f40f592c864e7a5ac))
* **input:** decide what a light-gun click means in one tested place ([676c963](https://github.com/ikari-pl/konCePCja/commit/676c96342817e21db9e08f65ae6f6d3a796fa139))
* **input:** press the SHIFT or CTRL a chord names with a joystick key ([f418370](https://github.com/ikari-pl/konCePCja/commit/f418370cffe88a76614188ad5aeae10827264f31))
* **ipc:** a stopped server has no port until it listens again ([fb0f2cc](https://github.com/ikari-pl/konCePCja/commit/fb0f2cc3553d58b789580d05966e3cc5b6a4347a))
* **ipc:** an ejected tape has no blocks to seek to ([ca32aaf](https://github.com/ikari-pl/konCePCja/commit/ca32aaf7c8b6b322f80d5551d38263ed47bbffc4))
* **ipc:** answer `screenshot window` from what the window did ([8957a7b](https://github.com/ikari-pl/konCePCja/commit/8957a7bd038723d8ae373d47a6cf8511b51edc9d))
* **ipc:** bound the steps and refuse events that wait for themselves ([ed18d80](https://github.com/ikari-pl/konCePCja/commit/ed18d80a40a126455ec7534a74505cc03031f603))
* **ipc:** change the tape deck and its audio lines with the machine held ([1101d80](https://github.com/ikari-pl/konCePCja/commit/1101d8051d7b1da9a68a8a673eda442ebd72983f))
* **ipc:** do not cut long paths and labels out of replies ([0b92d52](https://github.com/ikari-pl/konCePCja/commit/0b92d5240b218c302008470b5b93faef03ddedaf))
* **ipc:** do not overwrite a disc image, or stay paused after a bad sector ([dfe0476](https://github.com/ikari-pl/konCePCja/commit/dfe04760ba05c4c94f5b8897a2c8cc1456ede785))
* **ipc:** read registers and chips between frames ([72c4a04](https://github.com/ikari-pl/konCePCja/commit/72c4a04a76fe7b4752c9214832aeb1e9b6f2f781))
* **ipc:** read the drives for `status` between frames ([efb8bc1](https://github.com/ikari-pl/konCePCja/commit/efb8bc19fe3aed3cdfd0001fbe85552895648dd8))
* **ipc:** read the gfx palette with the machine held ([61453b1](https://github.com/ikari-pl/konCePCja/commit/61453b1b2ad72599c334e05790757acbd9b1b196))
* **ipc:** refuse a session path cut at a blank, unquote m4_sd_path ([cfddf9c](https://github.com/ikari-pl/konCePCja/commit/cfddf9c4af7330520412d60dfdf41b2237ce9bf6))
* **ipc:** report output files that could not be written ([1884628](https://github.com/ikari-pl/konCePCja/commit/18846286a64dcff01b6ff25b0727981729ae3618))
* **ipc:** run no command before the machine is built ([5d5f2df](https://github.com/ikari-pl/konCePCja/commit/5d5f2dfc14d7780fe16696e68a234b9df981834f))
* **ipc:** search only the new bytes of a long line for its end ([374a92f](https://github.com/ikari-pl/konCePCja/commit/374a92f9c28976df5e620405e2197bfc098bcd93))
* **ipc:** show a staged ram_size as pending ([d1b16ab](https://github.com/ikari-pl/konCePCja/commit/d1b16ab02909bcdec871d8f73c96e28f0633e542))
* **ipc:** split and check a command's words strictly ([2f9ef29](https://github.com/ikari-pl/konCePCja/commit/2f9ef29ccd4ea5b913dc018c47e1dca3f1983be4))
* **ipc:** take a one-digit sector id with a prefix ([b9e770b](https://github.com/ikari-pl/konCePCja/commit/b9e770b09464f1e509de2064b86b993466999c6c))
* **kcpc:** write at once when the frame runner itself asks ([cef78c4](https://github.com/ikari-pl/konCePCja/commit/cef78c499bc0fcdeff571d9d3537e1453d7e94f8))
* **m4:** |M4ROMOFF empties the ROM slot once ([8771249](https://github.com/ikari-pl/konCePCja/commit/87712499bf20f9c0bf8fce1e7d016bf5bbf17586))
* **m4:** a machine built without the M4 has no ROM of its own ([2055dc1](https://github.com/ikari-pl/konCePCja/commit/2055dc1e550a73b88e9ffdcef11d024e79c159e0))
* **m4:** change directory in one place, with the machine held ([7156d02](https://github.com/ikari-pl/konCePCja/commit/7156d0237908cda71b89968078b05f2a2e635e57))
* **m4:** close the open files on a reset ([525ae64](https://github.com/ikari-pl/konCePCja/commit/525ae645d7ff3010ec2139d155874eb29de1d628))
* **m4:** count sockets from one, and read the shared path in the test ([5bb8d16](https://github.com/ikari-pl/konCePCja/commit/5bb8d16c7221ab972767b45a81a2e4657805fc19))
* **m4:** decode paths under /sd/ as paths, and list names one way ([369c024](https://github.com/ikari-pl/konCePCja/commit/369c0249a5f518545738bcb3593150577b5cc192))
* **m4:** name a download's temporary file after the process ([287de06](https://github.com/ikari-pl/konCePCja/commit/287de06dbb2abad6850b21c501be393bf2411488))
* **m4:** refuse a download whose destination is a folder ([44771ae](https://github.com/ikari-pl/konCePCja/commit/44771aeb53c8ee8b6467672929aca9f30ffc1fed))
* **m4:** send the rest when the host takes part of a C_NETSEND ([adba4bb](https://github.com/ikari-pl/konCePCja/commit/adba4bbfc12d3068ce3548136ca349177a7672a9))
* **m4:** show the open file count against the real limit ([4f2a6fc](https://github.com/ikari-pl/konCePCja/commit/4f2a6fc474e2f3d6fdefc0fc48828261e778e62d))
* **machine:** do not copy from the empty character buffer on its first growth ([e4fddf6](https://github.com/ikari-pl/konCePCja/commit/e4fddf633f8e228a8ba9d94c19a48dd0d660f17e))
* **machine:** give a CRTC read the new character's byte on the Wake tier ([1db3e90](https://github.com/ikari-pl/konCePCja/commit/1db3e90c8d5bd643b0970818eb28c1a96f5eccd1))
* **machine:** take the Silicon Disc out of a rebuilt machine when it is off ([31425a1](https://github.com/ikari-pl/konCePCja/commit/31425a166f2a93f7575cb945ccab9ce05276eba4))
* **machine:** take the wake shadows afresh at every frame start ([fe2f7d8](https://github.com/ikari-pl/konCePCja/commit/fe2f7d80eb149bd65fad7a57fc5ff1c51a265ce2))
* **macos:** check the app inside a new disk image, and the Python that builds it ([87dfefa](https://github.com/ikari-pl/konCePCja/commit/87dfefa633cd0c94fba9b9a6a4016cdcf0676bfc))
* **media:** give the deck its tape together with the block table ([ed2bd38](https://github.com/ikari-pl/konCePCja/commit/ed2bd385919ea1d4baf1bc857671a4affda5dfb6))
* **media:** keep what programs write, and let the Speed Test touch none of it ([24afd5a](https://github.com/ikari-pl/konCePCja/commit/24afd5a902a4cd89e368abc891dbdf4d6ad0c507))
* **memory:** keep a live-loaded amsdos.rom off a Plus cartridge's page 3 ([5224253](https://github.com/ikari-pl/konCePCja/commit/5224253de073ffb738004372a6064967b52654bc))
* **mf2:** report the armed state from STOP to the &0066 fetch ([2cf148d](https://github.com/ikari-pl/konCePCja/commit/2cf148d5ee1ef7a8cbac4866979384b418c50bc8))
* **pacing:** charge each frame the time it ran on the machine ([14aad65](https://github.com/ikari-pl/konCePCja/commit/14aad6571d956ed17882d073a995a061c86a5639))
* **plotter:** store at most one turn of an arc ([358ef8d](https://github.com/ikari-pl/konCePCja/commit/358ef8de153b2316ae9729a21857609bbb0b3f82))
* **pokes:** a number that does not fit is an error, not a title ([1f81140](https://github.com/ikari-pl/konCePCja/commit/1f81140b531586775a8fe19c009401f4589b999d))
* **pokes:** read .pok files with one cheat per N line ([ea5d62a](https://github.com/ikari-pl/konCePCja/commit/ea5d62a61c5a383a1add8b482b4a89b429ab44fd))
* **profile:** leave the settings a profile does not name alone ([639cef4](https://github.com/ikari-pl/konCePCja/commit/639cef4e6d2b46bdf252e095b9ee9dd709224265))
* **record:** check a session file's sizes against the file ([fe4e446](https://github.com/ikari-pl/konCePCja/commit/fe4e446f04e5fc6bb446b55b7498d803810c060a))
* **record:** keep a YM recording that could not be written in full ([24738cc](https://github.com/ikari-pl/konCePCja/commit/24738cc6e99de3e313beb7d46902515a4b866873))
* **record:** keep the file a new recording would replace until it is whole ([edacdae](https://github.com/ikari-pl/konCePCja/commit/edacdae259c079ad05749540cf63b8ac1f44262b))
* **record:** keep the old file when a recording fails, and its permissions ([23655cf](https://github.com/ikari-pl/konCePCja/commit/23655cf867eedd9cc24be0755aaa57b36acea9f2))
* **record:** never replace a file that took the path since the start ([1c06c0b](https://github.com/ikari-pl/konCePCja/commit/1c06c0bc4f1a39a7b016643ce4536fb13c69072b))
* **record:** refuse a second recorder on a path until the first ends ([0a02053](https://github.com/ikari-pl/konCePCja/commit/0a02053bd1deda2249d4924db43aec41c6b52439))
* **rom:** load a ROM shorter than 16K over IPC as at boot ([1cdfc7d](https://github.com/ikari-pl/konCePCja/commit/1cdfc7d3780b35323b9de57b91ba46d9d9f33198))
* **scripts:** take the SDL patches out before moving SDL ([364941a](https://github.com/ikari-pl/konCePCja/commit/364941a213ef0aeb05a636980157dfcb4a90267a))
* second batch of fixes from the full review (hardware, files, UI, Linux, Windows) ([7e3eb79](https://github.com/ikari-pl/konCePCja/commit/7e3eb79a40b379d57cb92c28b1d32d8c1c6b1af8))
* **session:** end the replay at a reset or a loaded snapshot ([9f6f576](https://github.com/ikari-pl/konCePCja/commit/9f6f5760b9ef9fe5f4722f19848c01d6e3fcff50))
* **session:** finish a session recording at exit ([fb3730f](https://github.com/ikari-pl/konCePCja/commit/fb3730fb94e73ea4fc270fed942965a8e991f469))
* **session:** release the replay's keys when it ends ([6532948](https://github.com/ikari-pl/konCePCja/commit/6532948c4079dc12796b1d419e85898998faa237))
* **session:** replay on the Silicon Disc the recording started with ([b3cc789](https://github.com/ikari-pl/konCePCja/commit/b3cc78954bfa8ae51953f53a9c17859981a4ae17))
* **settings:** let the running machine take settings it only read at start ([25bc9dd](https://github.com/ikari-pl/konCePCja/commit/25bc9dd3c8b489303af7112ce6461a09f3da9f39))
* **snapshot:** leave the Silicon Disc's contents alone ([0ff1a41](https://github.com/ikari-pl/konCePCja/commit/0ff1a4164d69674f3ebbfa7f37390483bdab27e3))
* **snapshot:** survive a snapshot folder that cannot be read to the end ([ae797d9](https://github.com/ikari-pl/konCePCja/commit/ae797d983be3c1407b3bb3994303c9f28d715221))
* **symbiface:** attaching a missing image does not create it ([1636616](https://github.com/ikari-pl/konCePCja/commit/1636616f36a40d17ef29ebd298858fc59a85ced1))
* **symbiface:** keep a fitted hard disc image when images are mounted again ([622ee48](https://github.com/ikari-pl/konCePCja/commit/622ee48604811f6220ca6ca293d9b5e683683072))
* **symbiface:** track unsaved writes per drive, and keep them over a load ([55186e7](https://github.com/ikari-pl/konCePCja/commit/55186e7e6a99a8e150bddd42d594a9bff13185c3))
* **tape:** a block asked for on one tape does not move the next ([4f14bb4](https://github.com/ikari-pl/konCePCja/commit/4f14bb484125c190abb9c5691593ed7c6d5cd31c))
* **tape:** a loaded deck has not run out ([232bbaf](https://github.com/ikari-pl/konCePCja/commit/232bbafdff281945723ce3f2cc2bcc190aa32699))
* **tape:** close the line-out stream on the thread that feeds it ([7fbce75](https://github.com/ikari-pl/konCePCja/commit/7fbce757843fec9707ca1d00fd2f918e2018eb29))
* **telnet:** keep the client while a new connection is checked ([016c731](https://github.com/ikari-pl/konCePCja/commit/016c731c2e8e0b0202deccf438db16fe05879008))
* **threads:** share the frame counters and the status bar safely ([60fb763](https://github.com/ikari-pl/konCePCja/commit/60fb7635bb52a597ee02f65b366d37860f577fd8))
* **trace:** report a trace dump that did not all reach the disk ([18a192d](https://github.com/ikari-pl/konCePCja/commit/18a192d51a9bb141e9494f51e9a09c1bfafd3d1f))
* **ui:** closing Settings leaves a stop after the menu's pause alone ([ff365ab](https://github.com/ikari-pl/konCePCja/commit/ff365abbad4f678ff20d5e2da43539f5dc5b746b))
* **ui:** keep the F1 menu's keys off while it asks a question ([b563d38](https://github.com/ikari-pl/konCePCja/commit/b563d387c90533515dae07f28fa1314572f4d651))
* **ui:** make Settings apply, say or undo everything it offers ([6616f84](https://github.com/ikari-pl/konCePCja/commit/6616f84dbf61a6ca16e756ead7380a75ea6a6db9))
* **ui:** put the stand-in style back when Settings is cancelled ([d45d5aa](https://github.com/ikari-pl/konCePCja/commit/d45d5aa1cd15f0d0c16db55d686baddbf3eed321))
* **video:** convert frames for the surface they go to ([1010dbe](https://github.com/ikari-pl/konCePCja/commit/1010dbe9bd945a5cf93eb5d2266a5137774e3398))
* **video:** give the presenter a monitor colour and intensity ([9b0fbff](https://github.com/ikari-pl/konCePCja/commit/9b0fbffc39a525bf1cfac33d54f27967daef90fe))
* **video:** let the user choose the stand-in style for good ([98be673](https://github.com/ikari-pl/konCePCja/commit/98be673dc0d33ed3426807d6ae602426a342c2d8))
* **video:** place the picture by the monitor sync, not the end of HSYNC ([82c0468](https://github.com/ikari-pl/konCePCja/commit/82c0468079175ad4081e238f921ca396571fcfb2))
* **video:** publish only the frames converted for the window ([2072c28](https://github.com/ikari-pl/konCePCja/commit/2072c28a527a2901a0d1da0673c9f3c503cd5cca))
* **video:** show a finished frame before waiting out its time ([07ebe22](https://github.com/ikari-pl/konCePCja/commit/07ebe22bca5c18aa53755800e5b0f4d62b0fa6b7))
* **video:** show the last frame when a pause lands between two turns ([2871cdc](https://github.com/ikari-pl/konCePCja/commit/2871cdcdd4182272e65600369b98b2540a489f58))
* **wake:** let the printer latch see each write end ([8ef448a](https://github.com/ikari-pl/konCePCja/commit/8ef448aa3ff71066734efa9edeb85d0bf3bdd0b8))


### Performance

* **fast:** keep the batch running while a disc motor is on ([2954b82](https://github.com/ikari-pl/konCePCja/commit/2954b827335a2ce9f7c901ce25e31638306fba62))
* **hw:** keep the new sync rules out of the per-cycle hot path ([8129849](https://github.com/ikari-pl/konCePCja/commit/812984988b9269b6ae6190ce670766afa2e4a81a))
* **tiers:** keep Wake and Fast with the simple expansions plugged ([cb2fcd6](https://github.com/ikari-pl/konCePCja/commit/cb2fcd653acc43786b524356f07421456ccefb7e))
* **wake:** check the expansions only when one is plugged ([726de05](https://github.com/ikari-pl/konCePCja/commit/726de05ef3d6c1997a81688ade2cd5ccfdcbcd36))

## [6.12.0](https://github.com/ikari-pl/konCePCja/compare/v6.11.0...v6.12.0) (2026-12-25)


### Features

* **ipc:** say where an ejected disc's writes went ([6792f0c](https://github.com/ikari-pl/konCePCja/commit/6792f0c07e3698535a8aaa8d6e4cee0ccba565a2))


### Bug Fixes

* **core:** bound host RAM by the size it was built with ([c482a90](https://github.com/ikari-pl/konCePCja/commit/c482a9020962e304a6664040c80e427d8cd49ffc))
* **core:** hold the machine for GUI snapshots and session recordings ([4028408](https://github.com/ikari-pl/konCePCja/commit/4028408f3b3887249d8c747366693fac3b6fe81d))
* **core:** size a binary load by the RAM the machine has ([4385b85](https://github.com/ikari-pl/konCePCja/commit/4385b850eaadb92c706e5e96168ec18a8f761758))
* **devtools:** a selected byte takes digits only while its view has focus ([96cb7bd](https://github.com/ikari-pl/konCePCja/commit/96cb7bda520a7df0c1d910f03e5b4402b684b8d9))
* **devtools:** keep the debugger's keys from the emulator ([a5b1d9b](https://github.com/ikari-pl/konCePCja/commit/a5b1d9bb497dc27b6809600734ad5707d3b31191))
* **devtools:** leave quoted text alone in the assembler's Format ([5d4f793](https://github.com/ikari-pl/konCePCja/commit/5d4f793bc4a962e8ae50c5bce883a091f24c36b1))
* **disc:** tell a changed disc file by its contents too, not only its time ([ebbe3f8](https://github.com/ikari-pl/konCePCja/commit/ebbe3f84116d4b110c6bc1e2caae164d2c1066e7))
* **disc:** treat a disc file that cannot be read as changed ([8494867](https://github.com/ikari-pl/konCePCja/commit/8494867daffc7c872ee3c1bd5d22f7cbb9f91012))
* **dsk:** check side, track and size counts before parsing tracks ([bef963c](https://github.com/ikari-pl/konCePCja/commit/bef963c9f7c4f561921c927eee6ab596a2784e0a))
* **flux:** keep the timing of clean tracks when saving a coarser capture ([ab42a69](https://github.com/ikari-pl/konCePCja/commit/ab42a6937bb23899660a72f21bb8277cdde04df1))
* **ipc:** answer a path the system cannot take with an error ([3d2c5e4](https://github.com/ikari-pl/konCePCja/commit/3d2c5e4d1d733487f5258a649a4157de57e6e611))
* **ipc:** close connections that speak HTTP ([da7a9c8](https://github.com/ikari-pl/konCePCja/commit/da7a9c83735d786819304ead09aa9dcdcf8616cf))
* **ipc:** hold the machine for session commands, name the apply step ([5128c91](https://github.com/ikari-pl/konCePCja/commit/5128c91cd11c7e80814a350b8666f48aa6c8e84a))
* **ipf:** check track numbers and sizes, and scan sectors across the index ([f477a71](https://github.com/ikari-pl/konCePCja/commit/f477a714266572ee25cccbaa70b33dcf04740531))
* **keyboard:** guard the keyboard manager's state with a mutex ([f4fbbe2](https://github.com/ikari-pl/konCePCja/commit/f4fbbe2c2a81061e4f346e277765a803beceae04))
* **keyboard:** keep SHIFT and CONTROL down for as long as they are held ([7b73e2a](https://github.com/ikari-pl/konCePCja/commit/7b73e2a131cd5e149e99468a3f5b8b11cbd621a4))
* **keyboard:** release the CPC key that a host key pressed ([690fcc9](https://github.com/ikari-pl/konCePCja/commit/690fcc9a46497995023faba0c85a75b0ab28c0da))
* **keyboard:** send a key bound without Shift with SHIFT held ([8a7b169](https://github.com/ikari-pl/konCePCja/commit/8a7b169a838ee09661b162fa717fb5f3ac97ba99))
* lost disc writes, stuck keys, crashes and other faults from a full review ([7ae87c1](https://github.com/ikari-pl/konCePCja/commit/7ae87c178bce84affcb912bfff0febe9faa8c2ec))
* **m4:** |REN and |COPYF read their names in the ROM's order ([32e8d4a](https://github.com/ikari-pl/konCePCja/commit/32e8d4a6edf1c52b3ebf6f277cf6fddaa434d548))
* **m4:** a CPC socket whose peer left reports an error ([1a23ddb](https://github.com/ikari-pl/konCePCja/commit/1a23ddb6440f826ad37b7e32941f6628019117b3))
* **m4:** an upload is stored whole or refused ([8daa09d](https://github.com/ikari-pl/konCePCja/commit/8daa09dbc3147e1bc432f3a44a9f4abce20e3f85))
* **m4:** answer the ROM's 2048-byte reads in full ([1f1b9c4](https://github.com/ikari-pl/konCePCja/commit/1f1b9c410b967d27ee5efc5514791fe5e100d4bd))
* **m4:** check who asks when a browser leaves out Sec-Fetch-Site ([8196c1e](https://github.com/ikari-pl/konCePCja/commit/8196c1ee1f27905ceb0630cfd27d6bd42c2a0a5c))
* **m4:** let PowerShell in, and uploads only from our own page ([bd7535e](https://github.com/ikari-pl/konCePCja/commit/bd7535ef6bf943cb03c4e6352f7a8b40ad064ac7))
* **m4:** refuse a C_CONFIG offset outside the config buffer ([64caaa3](https://github.com/ikari-pl/konCePCja/commit/64caaa3df919eed48c689e1c2fbf56431015b3bf))
* **m4:** the web server refuses other web sites' requests ([8fcd183](https://github.com/ikari-pl/konCePCja/commit/8fcd1834af8b982e6c04bc35103517cdea5f2016))
* **macos:** ship a zip that starts, and nothing Apple has not accepted ([ada496e](https://github.com/ikari-pl/konCePCja/commit/ada496e3742f7782d04135564600ee8b2a5d0efe))
* **media:** keep disk save a copy, and write Save As beside the machine ([c078fae](https://github.com/ikari-pl/konCePCja/commit/c078faeff57c420f1bea8fd61a3e5b57b0ecf00e))
* **media:** leave a dump alone when its kept disc cannot replace it ([833002a](https://github.com/ikari-pl/konCePCja/commit/833002a79ab88520258356d89edb7b5d179bfdab))
* **media:** never lose what was written to a disc ([fa6b222](https://github.com/ikari-pl/konCePCja/commit/fa6b22280844892ae4fb59d443c7990d5d2a3838))
* **media:** read zip entry names that are not UTF-8 as code page 437 ([2844fa5](https://github.com/ikari-pl/konCePCja/commit/2844fa536ce47942c1443e44e2955ae20fea42e2))
* **media:** rename a drive's slot on the main thread ([1275a68](https://github.com/ikari-pl/konCePCja/commit/1275a6881c87f495fa332c1821c7228ba8ee9898))
* **media:** save kept discs at exit after a failed rebuild ([a4e7424](https://github.com/ikari-pl/konCePCja/commit/a4e74248e2011e2fda7f67b066c7326b596d9f04))
* **palette:** keep the keyboard in the search box and open over the window ([e6759c2](https://github.com/ikari-pl/konCePCja/commit/e6759c260941dc75c481072afcfd15d72e9701e5))
* **palette:** run menu actions instead of pressing a CPC key ([3487784](https://github.com/ikari-pl/konCePCja/commit/3487784066afb5c24acb1b51a3146c7e4beee222))
* **tape:** put the loaded tape in the deck of every new machine ([08c33ce](https://github.com/ikari-pl/konCePCja/commit/08c33ce10db8211a9ceea4a86cdc6442c9b7c560))
* **telnet:** refuse binary handshakes ([f79dd01](https://github.com/ikari-pl/konCePCja/commit/f79dd0136307d6decad2bd5bd1acaa43d4dcde45))
* **telnet:** survive reset connections and refuse HTTP ([50907fe](https://github.com/ikari-pl/konCePCja/commit/50907fe30d00831cb8bec1a7293cc75c8f982a9a))
* **ui:** hold the machine still for Save As ([ff3293f](https://github.com/ikari-pl/konCePCja/commit/ff3293f1398ffb098f3a8c2c428c698313fd491d))
* **windows:** make UTF-8 the process code page ([e277516](https://github.com/ikari-pl/konCePCja/commit/e277516e83e6f591d8f00bfacf0e3290b4eb4451))
* **windows:** read a config saved in the old code page as UTF-8 ([70df0eb](https://github.com/ikari-pl/konCePCja/commit/70df0eb88a01337cc2814d6f3728432d1bb43198))

## [6.11.0](https://github.com/ikari-pl/konCePCja/compare/v6.10.0...v6.11.0) (2026-12-24)


### Features

* auto-update (Sparkle on macOS, update notice on Windows and Linux) ([6726428](https://github.com/ikari-pl/konCePCja/commit/67264283dcdfe51aee1368d0dc25c604d1fef236))
* **update:** [updates] config and release-build flag ([1eda004](https://github.com/ikari-pl/konCePCja/commit/1eda0042d8f69e1e04779d9f94d0bfa367cee88e))
* **update:** checker thread with injectable fetch ([808f29b](https://github.com/ikari-pl/konCePCja/commit/808f29b3091c867782caf83d12de3131b19789c1))
* **update:** pure version, appcast and gate logic ([d73d5c2](https://github.com/ikari-pl/konCePCja/commit/d73d5c2dd9dda00cdfba0d5dd0bad61f310fdd1c))
* **update:** Sparkle 2 on macOS ([cdcae15](https://github.com/ikari-pl/konCePCja/commit/cdcae15fca531153b6e0bb2d856640f85435d4e2))
* **update:** topbar notice, consent prompt, Settings and palette ([7342884](https://github.com/ikari-pl/konCePCja/commit/73428844964b0fc3bd6620822de554f9aec7c5de))
* **update:** updater seam, startup wiring and IPC ([c770057](https://github.com/ikari-pl/konCePCja/commit/c770057498c6949a65437d08d7e5be8665e45bde))


### Bug Fixes

* **build:** macOS deps review follow-ups ([31a767e](https://github.com/ikari-pl/konCePCja/commit/31a767e014b9f50321340ec6b6fbfc940d62f687))
* **ci:** Windows migration paths use '/'; no curl flag without curl ([3d48945](https://github.com/ikari-pl/konCePCja/commit/3d48945c1749b191dce67f9d8e6a34c1fa43ec46))
* **macos:** clang-tidy findings in the bundle path helpers ([633c380](https://github.com/ikari-pl/konCePCja/commit/633c380df3add0f024c2076594de037a81f82c99))
* **macos:** keep save states and screenshots out of the app bundle ([d1baf13](https://github.com/ikari-pl/konCePCja/commit/d1baf136d0f00e9f2a3fa718ec37a9da48026f9d))
* **macos:** no per-frame probe; safer user-file moves ([a6575c6](https://github.com/ikari-pl/konCePCja/commit/a6575c6e0be46713b10dd3729d059eebb3edc231))
* **update:** early curl init; absolute -O paths ([85606b7](https://github.com/ikari-pl/konCePCja/commit/85606b72c86f358db86b95584322251eeaf7480f))
* **update:** harden appcast scanner ([9b04ba5](https://github.com/ikari-pl/konCePCja/commit/9b04ba5d8e62cdaea01b628981f25441de4eba4f))
* **update:** harden safe_link against paths that leave the prefix ([108a637](https://github.com/ikari-pl/konCePCja/commit/108a6379b85e26ae6b0f9b58f44789d568752908))
* **update:** keep offers through failed checks and skip older versions ([32f92b0](https://github.com/ikari-pl/konCePCja/commit/32f92b08d7baf82346874eb1cfe538ecd8c2d833))
* **update:** keep the check gap across midnight; unhang the abort test ([5b0abb8](https://github.com/ikari-pl/konCePCja/commit/5b0abb81a19d7955536b79eace577941df8b8b17))
* **update:** keep the deb recipe whole; cache the update view per generation ([0530c2e](https://github.com/ikari-pl/konCePCja/commit/0530c2e8beb401ce59c8829f1212e0947510d5f3))
* **update:** let the config path helpers move their result ([303c925](https://github.com/ikari-pl/konCePCja/commit/303c92575450e5d14cd964e786030e4956d1407c))
* **update:** narrow the update-quit answer; harden fetch and checks ([4cbd69f](https://github.com/ikari-pl/konCePCja/commit/4cbd69f5450074ddd7bcc712759941c8496816fd))
* **update:** review follow-ups ([c04eafc](https://github.com/ikari-pl/konCePCja/commit/c04eafc7aada76a5d4fd1a2e1ae42501d46355e2))
* **update:** review round 1 ([f3f71a9](https://github.com/ikari-pl/konCePCja/commit/f3f71a97e6fcde6b188ac0a1231de09c86a9f9b0))
* **update:** saturate the launch count ([2f6382f](https://github.com/ikari-pl/konCePCja/commit/2f6382f044755d536569684ee2d30ef7dff8ab92))
* **update:** save a config read from the app bundle to the profile ([3d5ae19](https://github.com/ikari-pl/konCePCja/commit/3d5ae1931baa3ee009b24c68ccc35fe16f43b9bd))
* **update:** small Sparkle and fetch follow-ups ([8ae1309](https://github.com/ikari-pl/konCePCja/commit/8ae13099878f58e4bd8860b475c0fc09a4e147f7))
* **update:** throttle failed checks and bound WinHTTP fetches ([85e0dc4](https://github.com/ikari-pl/konCePCja/commit/85e0dc47762af5f0c683d17a29dbce6451b8d279))
* **update:** unhang the abort test for good; keep update settings through Settings Cancel ([fc42d75](https://github.com/ikari-pl/konCePCja/commit/fc42d750859ff36ecf27cbb6b389372eaaea7152))

## [6.10.0](https://github.com/ikari-pl/konCePCja/compare/v6.9.1...v6.10.0) (2026-12-21)


### Features

* **ipc:** cart status reports the cartridge's .xpr block (beads-lfh8, beads-d5nw) ([916317a](https://github.com/ikari-pl/konCePCja/commit/916317a648a9ade5c6e75d5f4b2684389d8c5113))
* **picogx:** .xpr carts up to 1.5 MB and the block switch, measured on a GX4000 ([#213](https://github.com/ikari-pl/konCePCja/issues/213)) ([aaa3fe4](https://github.com/ikari-pl/konCePCja/commit/aaa3fe4cdc0ce9a81a25edad013dce24c35e937b))


### Bug Fixes

* **asic:** bytes 5 to 7 of a Plus sprite write its magnification too ([#231](https://github.com/ikari-pl/konCePCja/issues/231)) ([c36f217](https://github.com/ikari-pl/konCePCja/commit/c36f217f885590cede2ef5a7cc1f11092b44b989))
* **asic:** the Plus registers read back what a GX4000 gives ([#237](https://github.com/ikari-pl/konCePCja/issues/237)) ([b7b8da0](https://github.com/ikari-pl/konCePCja/commit/b7b8da0cacb30b1d9eee1674b8a039f02a5ac2ae))
* **asic:** the Plus sound DMA takes no time from the CPU ([#247](https://github.com/ikari-pl/konCePCja/issues/247)) ([5ab0739](https://github.com/ikari-pl/konCePCja/commit/5ab0739a3c7d488aa16efc1a692ff3cb338f2a5b))
* **asic:** the raster interrupt fires at the programmed line's HSYNC, as a GX4000 ([#218](https://github.com/ikari-pl/konCePCja/issues/218)) ([1a938b9](https://github.com/ikari-pl/konCePCja/commit/1a938b9dbf9debc9cc05303998eeac3fadea7cbb))
* **asic:** the sound DMA's LOOP goes back to the instruction after REPEAT ([#227](https://github.com/ikari-pl/konCePCja/issues/227)) ([71c9aee](https://github.com/ikari-pl/konCePCja/commit/71c9aeef72f14592b00a059a8ce34ac92b829ef3))
* **asic:** the sound DMA's REPEAT n runs the loop n times, not n + 1 ([#235](https://github.com/ikari-pl/konCePCja/issues/235)) ([0690c91](https://github.com/ikari-pl/konCePCja/commit/0690c91e9f3ff49f4749b1415581fb91c42393da)), closes [#234](https://github.com/ikari-pl/konCePCja/issues/234)
* **asic:** the vertical soft scroll counts its own rows, as a GX4000 ([#245](https://github.com/ikari-pl/konCePCja/issues/245)) ([00a689f](https://github.com/ikari-pl/konCePCja/commit/00a689f39a825e5caa85d55772428bcf2e98b890))
* **audio:** the AY's measured volume curve and a band-limited resampling ([#221](https://github.com/ikari-pl/konCePCja/issues/221)) ([f06fcc2](https://github.com/ikari-pl/konCePCja/commit/f06fcc25e703cdc3cfde8c37dccf60214e8c1fec))
* **crtc:** a Plus split has to be set before the display of its line ends, as on a GX4000 ([#225](https://github.com/ikari-pl/konCePCja/issues/225)) ([9905bb2](https://github.com/ikari-pl/konCePCja/commit/9905bb21cd429d22849706028a1a39ac9913d8a1))
* **crtc:** a Plus split on the frame's last line starts the next frame ([#239](https://github.com/ikari-pl/konCePCja/issues/239)) ([872d245](https://github.com/ikari-pl/konCePCja/commit/872d2457298ada9e0c4b99403fa8c4f08ea7e8bc))
* **ipc:** refuse reset before the machine is built (beads-nzhe) ([#216](https://github.com/ikari-pl/konCePCja/issues/216)) ([6280d2f](https://github.com/ikari-pl/konCePCja/commit/6280d2fa1f6ed846819695c12f0ad5fba2f61e17))
* **ipc:** wait for the first GUI window during startup ([#251](https://github.com/ikari-pl/konCePCja/issues/251)) ([18e2329](https://github.com/ikari-pl/konCePCja/commit/18e2329d0f817c7d4dad3bf43dff2231e775f143))
* **video:** show Plus sprites that begin left of or above the display ([#229](https://github.com/ikari-pl/konCePCja/issues/229)) ([6557694](https://github.com/ikari-pl/konCePCja/commit/6557694869f5c2e9be533be12b26c30b30cea435))
* **video:** sprites keep their Y when the display begins above the canvas ([#224](https://github.com/ikari-pl/konCePCja/issues/224)) ([1b29eda](https://github.com/ikari-pl/konCePCja/commit/1b29edaa2c21d5e5afaf9bba467557f07235e7dc))
* **z80:** a halted Z80 grants BUSRQ, so the Plus DMA runs during HALT ([#243](https://github.com/ikari-pl/konCePCja/issues/243)) ([29d3938](https://github.com/ikari-pl/konCePCja/commit/29d393888e74096ba0db0cf672c882fad08174ea))
* **z80:** an interrupt after EX (SP),HL or INC rr is served 1 us sooner ([#233](https://github.com/ikari-pl/konCePCja/issues/233)) ([800656e](https://github.com/ikari-pl/konCePCja/commit/800656e883217fcc7a634281db03e4978f5cddd3))

## [6.9.1](https://github.com/ikari-pl/konCePCja/compare/v6.9.0...v6.9.1) (2026-12-08)


### Bug Fixes

* **asic:** sprite RAM reads back 4 bits a pixel, the upper nibble 0 ([#210](https://github.com/ikari-pl/konCePCja/issues/210)) ([5dabaa1](https://github.com/ikari-pl/konCePCja/commit/5dabaa17dd684af877c6d4a05df65df492088223))
* **packaging:** every package carries only the files the program reads (beads-pfwk) ([#211](https://github.com/ikari-pl/konCePCja/issues/211)) ([03354e7](https://github.com/ikari-pl/konCePCja/commit/03354e72926035d26523a3f105dd84577fa6de5c))

## [6.9.0](https://github.com/ikari-pl/konCePCja/compare/v6.8.0...v6.9.0) (2026-12-08)


### Features

* **devtools:** Breakpoints and Symbols windows over KCPC in --connect (beads-3sp.7) ([#202](https://github.com/ikari-pl/konCePCja/issues/202)) ([f08157a](https://github.com/ikari-pl/konCePCja/commit/f08157aa18f51e6460098019ab6687ec71c308cd))


### Bug Fixes

* **macos:** a disk image that starts anywhere, and smoke tests for the .dmg and the Windows zips ([#204](https://github.com/ikari-pl/konCePCja/issues/204)) ([dbd72b9](https://github.com/ikari-pl/konCePCja/commit/dbd72b95cd570fd85175bf643dfd9acb0665fb49))
* **psg:** the hardware envelope steps every 8 x EP clocks, not 256 x EP ([#205](https://github.com/ikari-pl/konCePCja/issues/205)) ([ec59dc1](https://github.com/ikari-pl/konCePCja/commit/ec59dc1da5350533cc6d926f1c1ff4fbd0a8b351))

## [6.8.0](https://github.com/ikari-pl/konCePCja/compare/v6.7.0...v6.8.0) (2026-12-07)


### Features

* **config:** system.ram_fill, power-on RAM contents (incl. a model of real hardware) ([#171](https://github.com/ikari-pl/konCePCja/issues/171)) ([a04c819](https://github.com/ikari-pl/konCePCja/commit/a04c8193091aed16ba5a3329abf7c37bce7832d8))
* **connect:** koncepcja --connect &lt;port&gt; shows a remote core's frames, run state and pause/run (beads-3sp.3) ([#195](https://github.com/ikari-pl/konCePCja/issues/195)) ([622d60b](https://github.com/ikari-pl/konCePCja/commit/622d60b96f8d415de73275fc85545e0ce298930a))
* **connect:** typing into the remote core: one input sink for keys, joysticks and text (beads-3sp.4) ([#198](https://github.com/ikari-pl/konCePCja/issues/198)) ([1f9d3d2](https://github.com/ikari-pl/konCePCja/commit/1f9d3d2c79b0c57230fd1a5311ad55767f799589))
* **devtools:** IDebugTarget: Registers, Disassembly, Memory, Stack and stepping over KCPC in --connect (beads-3sp.6) ([#199](https://github.com/ikari-pl/konCePCja/issues/199)) ([f8f6610](https://github.com/ikari-pl/konCePCja/commit/f8f66106c47395318f6f4337fad71c98913e6472))
* **picogx:** PicoGX cartridge save channel (with behaviours measured on a real PicoGX) ([#179](https://github.com/ikari-pl/konCePCja/issues/179)) ([1760a55](https://github.com/ikari-pl/konCePCja/commit/1760a55c699eb8d01e23c3e32dd9d6fc075ab550))
* **snapshot:** the SNA v3 "CPC+" chunk, and a KCDV whole-board chunk ([#176](https://github.com/ikari-pl/konCePCja/issues/176)) ([358cd9b](https://github.com/ikari-pl/konCePCja/commit/358cd9b25204aad3b797f7b1d2e7b372e7eb5cc4))


### Bug Fixes

* **asic:** interrupt acknowledge per the documentation; DMA pause and PSG latch as a GX4000 ([#170](https://github.com/ikari-pl/konCePCja/issues/170)) ([71cda00](https://github.com/ikari-pl/konCePCja/commit/71cda0064b3a4a26764f32608ce5e12bfe5ef204))
* **debug:** watchpoint / I/O breakpoint stops finish the instruction that tripped them ([#168](https://github.com/ikari-pl/konCePCja/issues/168)) ([08d2fcb](https://github.com/ikari-pl/konCePCja/commit/08d2fcb0a98cbfb7530a2b3e01ebe8e59411cd0c))
* **kcpc:** a client is not sent events from before its HELLO (beads-9kj2) ([#189](https://github.com/ikari-pl/konCePCja/issues/189)) ([7ee2681](https://github.com/ikari-pl/konCePCja/commit/7ee2681a80cfdda5665dfdb2ac917957965d2d90))
* **recording:** WAV and AVI record the machine's output on a headless core (beads-vtww) ([#196](https://github.com/ikari-pl/konCePCja/issues/196)) ([372b07a](https://github.com/ikari-pl/konCePCja/commit/372b07a05d5b6fe6cdaffcabbcf8a3ab1d4c6c5d))
* **video:** Plus splits, palette writes and soft-scroll edges as a GX4000 ([#177](https://github.com/ikari-pl/konCePCja/issues/177)) ([23df908](https://github.com/ikari-pl/konCePCja/commit/23df9085a7ef7d978fac0a629ffa8b8e068b3db1))


### Performance

* **connect:** show frames on a pump of their own, off the request thread (beads-o24c) ([#201](https://github.com/ikari-pl/konCePCja/issues/201)) ([78ca9e9](https://github.com/ikari-pl/konCePCja/commit/78ca9e95513b13a94072f596946b08043bd72bda))

## [6.7.0](https://github.com/ikari-pl/konCePCja/compare/v6.6.0...v6.7.0) (2026-12-02)


### Features

* **ipc:** config save — persist the live configuration over IPC (beads-2rv7) ([#175](https://github.com/ikari-pl/konCePCja/issues/175)) ([11bfa30](https://github.com/ikari-pl/konCePCja/commit/11bfa30605a5f8fe5db98d2fc4b26898025eced0))
* **ipc:** trace &lt;n&gt; step-trace with per-instruction register and bank dump (beads-9ub) ([#169](https://github.com/ikari-pl/konCePCja/issues/169)) ([c665328](https://github.com/ikari-pl/konCePCja/commit/c6653283b1b72c77d6e413873bd67e93bcf66cd1))


### Bug Fixes

* **cmake:** glob test sources recursively so MSVC builds test/hw (beads-r9b2) ([#178](https://github.com/ikari-pl/konCePCja/issues/178)) ([2d1fc41](https://github.com/ikari-pl/konCePCja/commit/2d1fc41060cbd2fc57d1846d7b50612bc8de1e10))
* **gate_array:** value-initialise on reset so padding never reaches the state hash (beads-sw0j) ([#187](https://github.com/ikari-pl/konCePCja/issues/187)) ([b3d23a2](https://github.com/ikari-pl/konCePCja/commit/b3d23a299573ba4a8e2d4493724aa168ea66ab69))
* **ipc:** plotter export failure now names the OS reason (beads-ldjt) ([#173](https://github.com/ikari-pl/konCePCja/issues/173)) ([438637c](https://github.com/ikari-pl/konCePCja/commit/438637c35e978cd578a2a2e61d5331731880a4fc))
* **telnet:** clear the console output buffer on CPC reset (beads-dr4) ([#174](https://github.com/ikari-pl/konCePCja/issues/174)) ([dfa2208](https://github.com/ikari-pl/konCePCja/commit/dfa220806aa2bedaa65913d3742d79f7e3e618c6))
* **ui,net:** guard toasts and OSD text across threads; stop a reset socket killing the core (beads-um90, beads-x7ar) ([#186](https://github.com/ikari-pl/konCePCja/issues/186)) ([d02852c](https://github.com/ikari-pl/konCePCja/commit/d02852c2035f2babd85da4744d0c9ba26d336dcc))
* **ui:** bounds-check koncpc_set_renderer plugin_idx; path-join nits (beads-op21) ([#172](https://github.com/ikari-pl/konCePCja/issues/172)) ([e0f1b5a](https://github.com/ikari-pl/konCePCja/commit/e0f1b5a4a1835dabfe40387d66ae464890054d11))

## [6.6.0](https://github.com/ikari-pl/konCePCja/compare/v6.5.0...v6.6.0) (2026-11-06)


### Features

* **devtools:** trace file UI and Windows build tweaks ([#145](https://github.com/ikari-pl/konCePCja/issues/145)) ([11d3c43](https://github.com/ikari-pl/konCePCja/commit/11d3c43669c71450fa61428a7f302be5d0b6cd34))
* **input:** joystick-presses-keys mode, key capture, positional layout ([#152](https://github.com/ikari-pl/konCePCja/issues/152)) ([9dffe0a](https://github.com/ikari-pl/konCePCja/commit/9dffe0a10b4d014651be0bc899112db2ff922e3f))
* **kcpc:** C++ client library and frame-ring reader (beads-3sp.1) ([#151](https://github.com/ikari-pl/konCePCja/issues/151)) ([40d862e](https://github.com/ikari-pl/konCePCja/commit/40d862e811e8614b26f1593abd2362d94c2bafed))


### Bug Fixes

* **kcpc:** harden the C++ client: bounded sends, carried ERROR status, concurrent close, bounded keepalive, a ring reader that trusts no header (beads-3sp.11, beads-3sp.12) ([#159](https://github.com/ikari-pl/konCePCja/issues/159)) ([f15cdcd](https://github.com/ikari-pl/konCePCja/commit/f15cdcdbbd0d2c68181f77ab09fb39af46ab30f4))

## [6.5.0](https://github.com/ikari-pl/konCePCja/compare/v6.4.2...v6.5.0) (2026-10-31)


### Features

* **build:** the UI-free `koncepcja -H` links no SDL (beads-29zx) ([44d80cf](https://github.com/ikari-pl/konCePCja/commit/44d80cf4e96c5bfedba1beb51a53aed9c8a675a8))
* **build:** the UI-free `koncepcja -H` links no SDL (beads-29zx) ([#89](https://github.com/ikari-pl/konCePCja/issues/89)) ([44d80cf](https://github.com/ikari-pl/konCePCja/commit/44d80cf4e96c5bfedba1beb51a53aed9c8a675a8))
* **build:** the UI-free build is `koncepcja -H` and CI builds it (be… ([be321a3](https://github.com/ikari-pl/konCePCja/commit/be321a35b06d99a63e17a7fc575897fc7c6f21c2))
* **build:** the UI-free build is `koncepcja -H` and CI builds it (beads-6oa) ([#88](https://github.com/ikari-pl/konCePCja/issues/88)) ([be321a3](https://github.com/ikari-pl/konCePCja/commit/be321a35b06d99a63e17a7fc575897fc7c6f21c2))
* **kcpc:** binary frontend server skeleton on port 6545 (beads-3o1.1) ([#92](https://github.com/ikari-pl/konCePCja/issues/92)) ([4a7aa1a](https://github.com/ikari-pl/konCePCja/commit/4a7aa1ac0862e58a41706eb95a513da4025c3671))
* **kcpc:** breakpoints, pushed hits and step over/out/to (beads-3o1.5) ([#97](https://github.com/ikari-pl/konCePCja/issues/97)) ([3f27030](https://github.com/ikari-pl/konCePCja/commit/3f27030f65d8689f6bd90915b0c0ed5a0d8fc08e))
* **kcpc:** control role and machine writes: CONTROL, REGS_SET, MEM_WRITE (beads-3o1.3) ([#95](https://github.com/ikari-pl/konCePCja/issues/95)) ([69e2d30](https://github.com/ikari-pl/konCePCja/commit/69e2d30b28573f94aa1b2741010ca86543acabd7))
* **kcpc:** DevTools data: CHIP_GET, ASIC page, symbols, FB_INFO, media/symbol/machine events (beads-3o1.7) ([#99](https://github.com/ikari-pl/konCePCja/issues/99)) ([41b78a2](https://github.com/ikari-pl/konCePCja/commit/41b78a2a49dc16f4706a950d65a5c3fa2919b47b))
* **kcpc:** FB_INFO names the frame ring, EVT_FRAME carries fb_seq, tools/fb_dump (beads-0ir.3) ([#149](https://github.com/ikari-pl/konCePCja/issues/149)) ([0ccb93b](https://github.com/ikari-pl/konCePCja/commit/0ccb93bf3a2acee3bc84c0863ab3fc7eea45cff7))
* **kcpc:** input: KEY, KEYS_RELEASE, TEXT, MOUSE, INPUT_STATE (beads-3o1.6) ([#98](https://github.com/ikari-pl/konCePCja/issues/98)) ([2a3c6fc](https://github.com/ikari-pl/konCePCja/commit/2a3c6fc2ae526137691f0bb965a7494b5eb00df4))
* **kcpc:** light gun opcode GUN in the reserved input range (beads-il6h) ([#146](https://github.com/ikari-pl/konCePCja/issues/146)) ([5df094a](https://github.com/ikari-pl/konCePCja/commit/5df094a41b6e27e5cef24239f4a4756ff12b000e))
* **kcpc:** machine reads through a frame-boundary gate: REGS_GET, MEM_INFO, MEM_READ (beads-3o1.2) ([#93](https://github.com/ikari-pl/konCePCja/issues/93)) ([d5a6b01](https://github.com/ikari-pl/konCePCja/commit/d5a6b012bf89aa487259563025a28b44f32327da))
* **kcpc:** media, snapshots and configuration over the binary protocol (beads-rcyq) ([#102](https://github.com/ikari-pl/konCePCja/issues/102)) ([60bb0eb](https://github.com/ikari-pl/konCePCja/commit/60bb0eb0b2eaed2d18b04d7d129d01170563967a))
* **kcpc:** publish every frame to a shared-memory ring (beads-0ir.2) ([#148](https://github.com/ikari-pl/konCePCja/issues/148)) ([46c23d9](https://github.com/ikari-pl/konCePCja/commit/46c23d971489e32ed701a31fada56b7c2eaf567e))
* **kcpc:** run control and pushed events: SUBSCRIBE, PAUSE/RUN/RESET/STEP (beads-3o1.4) ([#96](https://github.com/ikari-pl/konCePCja/issues/96)) ([f8ffdac](https://github.com/ikari-pl/konCePCja/commit/f8ffdac45bc451bb72caf41cc76594a39b134c21))
* **test:** KONCPC_TEST_WINDOW keeps test windows out of the user's way ([fb40b1f](https://github.com/ikari-pl/konCePCja/commit/fb40b1fe205cf344f97849ac322547a80014e177))
* **test:** KONCPC_TEST_WINDOW keeps test windows out of the user's way ([#78](https://github.com/ikari-pl/konCePCja/issues/78)) ([fb40b1f](https://github.com/ikari-pl/konCePCja/commit/fb40b1fe205cf344f97849ac322547a80014e177))


### Bug Fixes

* **build:** m4board_http declares back_surface as HostSurface (beads-… ([44d80cf](https://github.com/ikari-pl/konCePCja/commit/44d80cf4e96c5bfedba1beb51a53aed9c8a675a8))
* **cartridge:** a cartridge loaded into a running machine is the one the board reads ([#106](https://github.com/ikari-pl/konCePCja/issues/106)) ([90871e3](https://github.com/ikari-pl/konCePCja/commit/90871e365025667dae44e285ee9e282544a47e92))
* **core:** a lease waiting for the machine does not keep its holder from reading alone (beads-0nj8) ([#138](https://github.com/ikari-pl/konCePCja/issues/138)) ([2ad15eb](https://github.com/ikari-pl/konCePCja/commit/2ad15eba3dd9910a1c77a4b7e2280ac711abba84))
* **core:** a pauser is no longer starved of the pause mutex (beads-m1lz) ([#119](https://github.com/ikari-pl/konCePCja/issues/119)) ([73e5acf](https://github.com/ikari-pl/konCePCja/commit/73e5acff10dcdfde0738592caafb14b731ed18be))
* **core:** a walk that sees a breakpoint stop always finds its hit (beads-1meo) ([#131](https://github.com/ikari-pl/konCePCja/issues/131)) ([8730bda](https://github.com/ikari-pl/konCePCja/commit/8730bdaf74da36154c348f4e73fbaf1ae05e78d6))
* **core:** exit puts a zipped disc's written-back DSK on the Recent list (beads-8c1o) ([#127](https://github.com/ikari-pl/konCePCja/issues/127)) ([8cbf49d](https://github.com/ikari-pl/konCePCja/commit/8cbf49dd96c658e101a111f110136080dcb812d1))
* **core:** exit writes back the Symbiface IDE image's unsaved writes (beads-ssqd) ([#125](https://github.com/ikari-pl/konCePCja/issues/125)) ([7f21133](https://github.com/ikari-pl/konCePCja/commit/7f21133285a51d6356935f91afd32d1dadca4808))
* **core:** pause-lease holders on two threads take turns with the machine (beads-nhfy) ([#135](https://github.com/ikari-pl/konCePCja/issues/135)) ([e36b3af](https://github.com/ikari-pl/konCePCja/commit/e36b3afb4d4925b299f2981bcc30ca9adcf71932))
* **core:** the frame runner wakes on time from its pacing sleep (beads-fijd) ([#137](https://github.com/ikari-pl/konCePCja/issues/137)) ([e64d9b2](https://github.com/ikari-pl/konCePCja/commit/e64d9b265fb99f78e51efdd61cbf8dbf515f1cd5))
* **core:** the quit dialog also asks about an unsaved Symbiface IDE image (beads-nfz8) ([#132](https://github.com/ikari-pl/konCePCja/issues/132)) ([c207607](https://github.com/ikari-pl/konCePCja/commit/c207607716e472ea8abe7bbf6c56164b892ccf9a))
* **core:** the startup manifest reports the tier the machine runs (beads-m9dq) ([#121](https://github.com/ikari-pl/konCePCja/issues/121)) ([544b298](https://github.com/ikari-pl/konCePCja/commit/544b298d8d9ef84c7844e0f98ee8abde6da42f4e))
* **debug:** a breakpoint a step walk steps onto is hit once (beads-w88g) ([#117](https://github.com/ikari-pl/konCePCja/issues/117)) ([13f3a45](https://github.com/ikari-pl/konCePCja/commit/13f3a45efa53365c3b281b0e606f1071b6c1cca3))
* **debug:** a second I/O breakpoint on the same port and mask is armed (beads-lj1t) ([#108](https://github.com/ikari-pl/konCePCja/issues/108)) ([a831d04](https://github.com/ikari-pl/konCePCja/commit/a831d04aa2c66e84b160aaedf2dc033e0472201d))
* **debug:** wait bp reports an I/O breakpoint stop as one, with the real PC (beads-llnn) ([#113](https://github.com/ikari-pl/konCePCja/issues/113)) ([41409e1](https://github.com/ikari-pl/konCePCja/commit/41409e19079018a1483513e4394eea193b447304))
* **devtools:** memory edits, gfx paint and the assembler write as one change under a lease (beads-tddf) ([#142](https://github.com/ikari-pl/konCePCja/issues/142)) ([3b69023](https://github.com/ikari-pl/konCePCja/commit/3b69023444567a19ebb0f5b6ea4d3c5de3b2d8cf))
* **disk:** a disc from a .zip is written back as a DSK beside the archive, never into it ([#107](https://github.com/ikari-pl/konCePCja/issues/107)) ([62704b1](https://github.com/ikari-pl/konCePCja/commit/62704b13ebc209637c62f6c68589bd3e31503921))
* **disk:** a disc's unsaved writes go back to its own file, not the one being loaded ([#104](https://github.com/ikari-pl/konCePCja/issues/104)) ([241ddda](https://github.com/ikari-pl/konCePCja/commit/241dddaf689245e526bb9e5452997ef70ddd7018))
* **disk:** an exit nobody is asked about writes a disc's unsaved writes back (beads-lgul) ([#111](https://github.com/ikari-pl/konCePCja/issues/111)) ([29d06b2](https://github.com/ikari-pl/konCePCja/commit/29d06b29ee36a6abaad40127076a643d2beb0348))
* **gui:** a Pause clicked under another actor's lease is not taken for a Run (beads-wwz8) ([#110](https://github.com/ikari-pl/konCePCja/issues/110)) ([abbfab4](https://github.com/ikari-pl/konCePCja/commit/abbfab45a2965ed984c1a9bc2e8f4bb293120bb9))
* **gui:** a Run the user asks for is not dropped under another actor's pause lease (beads-jlbg) ([#101](https://github.com/ikari-pl/konCePCja/issues/101)) ([7504976](https://github.com/ikari-pl/konCePCja/commit/75049767c98ea0452b4787f8cd11e9fca6bfbd0b))
* **gui:** auto-pause only runs a machine it stopped itself (beads-z6yz) ([#112](https://github.com/ikari-pl/konCePCja/issues/112)) ([2e0ef76](https://github.com/ikari-pl/konCePCja/commit/2e0ef7630822226844225c1a17f52cc01bf8faca))
* **ipc,m4:** off-thread frame readers use the canonical Machine frame (beads-0ir.1) ([#144](https://github.com/ikari-pl/konCePCja/issues/144)) ([d80f9eb](https://github.com/ikari-pl/konCePCja/commit/d80f9eba2bbc674a5be11dcfa15a870e1f0c2e37))
* **ipc:** config set crtc_type|silicon_disc holds the machine still (beads-7h32) ([#122](https://github.com/ikari-pl/konCePCja/issues/122)) ([b9575b1](https://github.com/ikari-pl/konCePCja/commit/b9575b10fa76ef72008e9cebefa76e57cee1ef15))
* **ipc:** pause and wait pc's timeout answer once the machine has stopped (beads-veb0) ([#120](https://github.com/ikari-pl/konCePCja/issues/120)) ([f2749a0](https://github.com/ikari-pl/konCePCja/commit/f2749a019454b1b5f0a4340fb776ab47c665319a))
* **ipc:** pc= and mem= events fire through the bus probe (beads-uj1c) ([6627721](https://github.com/ikari-pl/konCePCja/commit/66277218e9de93fcca5c9ed564e90b650f0e854b))
* **ipc:** pc= and mem= events fire through the bus probe (beads-uj1c) ([#82](https://github.com/ikari-pl/konCePCja/issues/82)) ([6627721](https://github.com/ikari-pl/konCePCja/commit/66277218e9de93fcca5c9ed564e90b650f0e854b))
* **ipc:** reg set HALT is refused instead of answering OK and changing nothing ([#100](https://github.com/ikari-pl/konCePCja/issues/100)) ([0d9a6c5](https://github.com/ikari-pl/konCePCja/commit/0d9a6c5d0c212d9fe08a165815678950d2442b46))
* **ipc:** screenshots save the machine's canonical frame, copied between two frames (beads-2hoi) ([#147](https://github.com/ikari-pl/konCePCja/issues/147)) ([9c561e8](https://github.com/ikari-pl/konCePCja/commit/9c561e85c045f140b40e69f2880834ee6a1ae931))
* **ipc:** text IPC memory writes are one change, never beside a running frame (beads-nlho) ([#140](https://github.com/ikari-pl/konCePCja/issues/140)) ([a78eb61](https://github.com/ikari-pl/konCePCja/commit/a78eb6140b1ed3e4c772dc49e38ce2dd8c10c976))
* **ipc:** the frame-step counter has an owner; a second starter is refused (beads-y3tm) ([#129](https://github.com/ikari-pl/konCePCja/issues/129)) ([875cc5b](https://github.com/ikari-pl/konCePCja/commit/875cc5ba7539736ab04d5e27930db09fe665674d))
* **ipc:** wait bp drops the hit of a stop the machine has been run out of ([#103](https://github.com/ikari-pl/konCePCja/issues/103)) ([efc8465](https://github.com/ikari-pl/konCePCja/commit/efc84652ca7cb44b0fb68a4576b66ea66089a507))
* **ipc:** wait vbl's ERR 408 answers once the machine has stopped (beads-wrkg) ([#118](https://github.com/ikari-pl/konCePCja/issues/118)) ([0b25e78](https://github.com/ikari-pl/konCePCja/commit/0b25e78c8bf61a640c524fb99e2716946fa9fe70))
* **kcpc:** a write beside readers is taken at the frame boundary, not under a lease (beads-df1x) ([#133](https://github.com/ikari-pl/konCePCja/issues/133)) ([890811f](https://github.com/ikari-pl/konCePCja/commit/890811f6840a4ee6762f3c09262d8c4908957de9))
* **kcpc:** writes on an unpaced machine, and writes sent together, are one frame-boundary change each (beads-dws9) ([#136](https://github.com/ikari-pl/konCePCja/issues/136)) ([60db961](https://github.com/ikari-pl/konCePCja/commit/60db961aca7c656816ff637f1d6ae64e35a02978))
* **log:** one log line is one locked write (beads-2qcw) ([#123](https://github.com/ikari-pl/konCePCja/issues/123)) ([c17986b](https://github.com/ikari-pl/konCePCja/commit/c17986b0ebe046c6662078d38ba59ecb7bdaafc2))
* **loop:** -H honours the speed limiter; auto frameskip keys on the p… ([43c4d57](https://github.com/ikari-pl/konCePCja/commit/43c4d5724bced65d78cb9315a5505bd62eebf362))
* **loop:** -H honours the speed limiter; auto frameskip keys on the pacer ([#79](https://github.com/ikari-pl/konCePCja/issues/79)) ([43c4d57](https://github.com/ikari-pl/konCePCja/commit/43c4d5724bced65d78cb9315a5505bd62eebf362))
* **loop:** pause leases exclude the frame under -H (beads-b0bj) ([ee55e5a](https://github.com/ikari-pl/konCePCja/commit/ee55e5a0c40e1287fb7aa93adcb0ca86d78aa167))
* **loop:** pause leases exclude the frame under -H (beads-b0bj) ([#81](https://github.com/ikari-pl/konCePCja/issues/81)) ([ee55e5a](https://github.com/ikari-pl/konCePCja/commit/ee55e5a0c40e1287fb7aa93adcb0ca86d78aa167))
* **pacing:** a stop shorter than 250 ms is not repaid as a burst of unpaced frames (beads-drzi) ([#105](https://github.com/ikari-pl/konCePCja/issues/105)) ([e6a977a](https://github.com/ikari-pl/konCePCja/commit/e6a977a5594fcd0bbe9cd9b9710dfb78643a7d6e))
* **pause:** lease holders let go through one call that says what they mean (beads-mk1w) ([#94](https://github.com/ikari-pl/konCePCja/issues/94)) ([3c24ea2](https://github.com/ikari-pl/konCePCja/commit/3c24ea2ca33a4667c4521e713e95c7aa607bba84))
* **sdisc:** a Silicon Disc enabled at run time is fitted on the board (beads-t9vs) ([#134](https://github.com/ikari-pl/konCePCja/issues/134)) ([8e60597](https://github.com/ikari-pl/konCePCja/commit/8e60597cd841afb887367d22b03a45d7ac5f4649))
* **sdisc:** save, load and clear act on the disc the CPC is using (beads-mtfy) ([#130](https://github.com/ikari-pl/konCePCja/issues/130)) ([fa59a9a](https://github.com/ikari-pl/konCePCja/commit/fa59a9a77e4fb0054c3a228eab541337251826c7))
* **tape:** a tape file that is refused leaves the deck as it was (beads-ow6r) ([#115](https://github.com/ikari-pl/konCePCja/issues/115)) ([bea5349](https://github.com/ikari-pl/konCePCja/commit/bea53496137bf0d7d835434baee704be35c00865))

## [6.4.2](https://github.com/ikari-pl/konCePCja/compare/v6.4.1...v6.4.2) (2026-10-07)


### Bug Fixes

* **debug:** a step refreshes the chip views, so rom:LO follows the ROM-switch OUT ([#73](https://github.com/ikari-pl/konCePCja/issues/73)) ([9f72b87](https://github.com/ikari-pl/konCePCja/commit/9f72b8729c0229a6331725dd85e10050d5ac1821))
* **debug:** register edits no longer drop or replay the instruction in flight ([#70](https://github.com/ikari-pl/konCePCja/issues/70)) ([2188f73](https://github.com/ikari-pl/konCePCja/commit/2188f73d9b17dd3056cf21f416c2e6b2610dc499))
* **ipc:** wait vbl counts real frames instead of sleeping 20ms per blank ([#75](https://github.com/ikari-pl/konCePCja/issues/75)) ([8d41091](https://github.com/ikari-pl/konCePCja/commit/8d410919e0cfeeef1fe6892a7ba0b53a23c5a3d9))
* **serial:** IPC and the Serial Terminal drive the board's rs232 card ([#72](https://github.com/ikari-pl/konCePCja/issues/72)) ([d9db998](https://github.com/ikari-pl/konCePCja/commit/d9db998e52fcba961c9bb7550a27da0c1903cc37))
* **serial:** keep a swapped-out backend alive until its last send returns ([#71](https://github.com/ikari-pl/konCePCja/issues/71)) ([303afd5](https://github.com/ikari-pl/konCePCja/commit/303afd57ed27d5d40e140be7457423f638d87c42))

## [6.4.1](https://github.com/ikari-pl/konCePCja/compare/v6.4.0...v6.4.1) (2026-10-07)


### Bug Fixes

* **devtools:** Registers window corrupted a paused machine; settle the inject test with step frame ([#68](https://github.com/ikari-pl/konCePCja/issues/68)) ([7684728](https://github.com/ikari-pl/konCePCja/commit/7684728356ebde94864c29ac849ed2367b574344))

## [6.4.0](https://github.com/ikari-pl/konCePCja/compare/v6.3.1...v6.4.0) (2026-10-06)


### Features

* **trace:** CPCT v0 bus-event tap and rig for the CPCień shadow twin ([#61](https://github.com/ikari-pl/konCePCja/issues/61)) ([6737fb3](https://github.com/ikari-pl/konCePCja/commit/6737fb37762c32db38bbcf2f069f03643f57b926))
* **ui:** Cmd+O / Cmd+S host chords; Eject and DevTools in the pause hub; topbar Fullscreen/Screenshot ([#60](https://github.com/ikari-pl/konCePCja/issues/60)) ([dba7714](https://github.com/ikari-pl/konCePCja/commit/dba7714197739325cd15ec8a5c38481b4693f0c9))


### Bug Fixes

* -i launches through the firmware; fullscreen/window over IPC; profile config outranks the checkout; wait vbl timeout; docs ([#57](https://github.com/ikari-pl/konCePCja/issues/57)) ([aec1b93](https://github.com/ikari-pl/konCePCja/commit/aec1b9306ba317611687bc887e6f83075bcd94f2))
* **host:** programmatic quits never raise the unsaved-disk dialog ([#65](https://github.com/ikari-pl/konCePCja/issues/65)) ([f079648](https://github.com/ikari-pl/konCePCja/commit/f0796482df3d097e430e97e03ea6fa2181408643))
* **ipc:** reliable input key taps; disk put file type; gun gate seeded from config; manifest policy+effective tier; load updates MRU; ship the IPC doc; AGENTS.md drift guard ([#63](https://github.com/ikari-pl/konCePCja/issues/63)) ([8acf9da](https://github.com/ikari-pl/konCePCja/commit/8acf9daa8efe93446a46647f1b3443e65816cccd))
* **release:** ship LICENSE.md and NOTICE.md in every archive, not the stock GPLv2 text ([#59](https://github.com/ikari-pl/konCePCja/issues/59)) ([9d48c2b](https://github.com/ikari-pl/konCePCja/commit/9d48c2b731806c978128a1d55257537734042cf7))
* **serial:** TCP connect resolution and I/O error checks; loadConfiguration stops writing globals; bounded quiescence waits; flux size-mismatch test ([#64](https://github.com/ikari-pl/konCePCja/issues/64)) ([5046645](https://github.com/ikari-pl/konCePCja/commit/50466456ce6cbd510d6980f0c31f1fa0cdc113e9))
* **ui:** Disassembly step toolbar; Disc Tools refresh on swap; toasts on the focused viewport; Options button order and Cancel revert; native menu shortcuts ([#62](https://github.com/ikari-pl/konCePCja/issues/62)) ([6ae3ba5](https://github.com/ikari-pl/konCePCja/commit/6ae3ba565e0fd26d37cc24e33a71444c686005be))

## [6.3.1](https://github.com/ikari-pl/konCePCja/compare/v6.3.0...v6.3.1) (2026-09-16)


### Bug Fixes

* **config:** keep hand edits across the exit-time save; add a host keyboard layout setting ([#54](https://github.com/ikari-pl/konCePCja/issues/54)) ([ae098ee](https://github.com/ikari-pl/konCePCja/commit/ae098ee13a056a66fe4048f0ce6d5317ef94e23e))
* **review:** bound the wide side of the persisted-size gate by height; size the scale picker from the shared geometry ([8ff33ea](https://github.com/ikari-pl/konCePCja/commit/8ff33ea459864d4789a7fc4f85302abaec80d95c))
* **review:** gate the launch-time window restore; test compute_scale's stretch placement ([0a549f5](https://github.com/ikari-pl/konCePCja/commit/0a549f5affbf00fad3e587b871f548a01e5dfccc))
* **video:** defer the Fullscreen menu toggle and size the window on every reinit ([e14bef2](https://github.com/ikari-pl/konCePCja/commit/e14bef26d3ab2505fbc3f8b597a4691b4ab7515e))
* **video:** defer the Fullscreen menu toggle and size the window on every reinit ([180bbd4](https://github.com/ikari-pl/konCePCja/commit/180bbd492a89b3d7210fe16aa3847ced872dd1c8))

## [6.3.0](https://github.com/ikari-pl/konCePCja/compare/v6.2.5...v6.3.0) (2026-09-15)


### Features

* **ipc:** add ~SEMICOLON~ autotype token ([#50](https://github.com/ikari-pl/konCePCja/issues/50)) ([b8fe3d4](https://github.com/ikari-pl/konCePCja/commit/b8fe3d4ee87d4273236f7d283544a8612da8a345))
* **ipc:** add disk status, save, and eject commands ([40c4e78](https://github.com/ikari-pl/konCePCja/commit/40c4e7823e00a11abb0c10de7a9c140567527233))
* **ipc:** add disk status, save, and eject commands (beads-csl7.3) ([bc499c7](https://github.com/ikari-pl/konCePCja/commit/bc499c7d4947ae914d1e5a5224f240b4c40f45aa))


### Bug Fixes

* **debug:** count frame depth in step-out, and converge the step commands ([4b0ac78](https://github.com/ikari-pl/konCePCja/commit/4b0ac7805a83c51f440aa20baadc97ae247f92de))
* **debug:** count frame depth, and close the review's whole finding set ([0c3bffb](https://github.com/ikari-pl/konCePCja/commit/0c3bffb3808a5da5fa9db7b4a50360adb8165d31))
* **debug:** gate step-out on a real RET, not on SP alone ([9f8879f](https://github.com/ikari-pl/konCePCja/commit/9f8879f09a68fbfa9a6d01233b1a8cd5e19ac77b))
* **debug:** require the stack to have unwound, not just a return at depth 0 ([45a9ff0](https://github.com/ikari-pl/konCePCja/commit/45a9ff098b09e224ec936e9da3c5c8901c856318))
* **debug:** track entered frames by return slot, and bound the IPC step wait ([1ba61c6](https://github.com/ikari-pl/konCePCja/commit/1ba61c6d3347dae014c1f732bdc20c5994a9b0c0))
* **ipc:** don't trim a trailing space from input type/autotype text ([#49](https://github.com/ikari-pl/konCePCja/issues/49)) ([1fa1665](https://github.com/ikari-pl/konCePCja/commit/1fa166568d2af759f5fd789456c83bda11c3b475))
* **ipc:** flush dirty writes before clearing drive path on eject ([fffcd3d](https://github.com/ikari-pl/konCePCja/commit/fffcd3d805fa5081d97cfc9b6c06153d86ee4a5b))

## [6.2.5](https://github.com/ikari-pl/konCePCja/compare/v6.2.4...v6.2.5) (2026-09-09)


### Bug Fixes

* address code review findings on debugger/IPC/Options PR ([12c51a5](https://github.com/ikari-pl/konCePCja/commit/12c51a5ab88d350c38bf4ec12c766441db48d73a))
* close debugger, IPC and options gaps ([0e9a5f9](https://github.com/ikari-pl/konCePCja/commit/0e9a5f9387bbfd9229cc4458c45bff11b368aa89))
* close debugger, IPC, and Options gaps ([3c070be](https://github.com/ikari-pl/konCePCja/commit/3c070beb1bc3657fe91e77d47c86058d23563e93))
* **gpu:** declare DXBC among the device's shader formats ([2e26aa4](https://github.com/ikari-pl/konCePCja/commit/2e26aa4a163d5853f981009a1a5489b9bbb58abf))
* hold pause lease through destructive quiescence sections ([e41485e](https://github.com/ikari-pl/konCePCja/commit/e41485e73d6691f551751ff7d2a05250cea63371))
* honour --view=ram on mem compare/find for agent parity ([1830805](https://github.com/ikari-pl/konCePCja/commit/18308055c60a0bc81ccae011afd821f63ec9df63))
* **ipc:** bind exclusively on Windows so the port scan works ([f4ae745](https://github.com/ikari-pl/konCePCja/commit/f4ae74517bbbda3c59fd394d89debd0e1687a0ac))
* **ipc:** report the Gate Array counter for R52 in the crtc dump ([e8e1310](https://github.com/ikari-pl/konCePCja/commit/e8e13103dd09aa78c9a85b8ef8579fe43dd3a60f))
* pause leases, live disk sync, RAM-view mem, and profile rebuild ([346a89c](https://github.com/ikari-pl/konCePCja/commit/346a89c1487cf6373301b32977e4e7dd43363c48))
* quiesce and rebuild on mid-run profile load ([40c3f33](https://github.com/ikari-pl/konCePCja/commit/40c3f33bfb421f04a27f500287f568ccf6aa5918))
* **review:** keep pause-lease, flux, and disk views honest ([13db3b7](https://github.com/ikari-pl/konCePCja/commit/13db3b7c8b3ea8060e101e7bbb0b3daffa147b81))
* sync Disc Tools/IPC disk edits with the live FDC medium ([0e76fd0](https://github.com/ikari-pl/konCePCja/commit/0e76fd0dfb836324a1b3724645f3522fc6b54088))
* **test:** make M4HttpTest recover from cross-suite SD/port pollution ([6663392](https://github.com/ikari-pl/konCePCja/commit/6663392c3fc4af92eb86efdcab7b5df0f210560c))
* **windows:** IPC port hijack, standalone exe, zip litter, and R52 reporting ([58966b8](https://github.com/ikari-pl/konCePCja/commit/58966b853ff563c977d5ddbd96076cb5cd1bb23a))
* **windows:** stage runtime assets next to the executable ([c493272](https://github.com/ikari-pl/konCePCja/commit/c49327249ae4687332917ab83cc546d201ebe918))
* **zip:** stop leaving temporary files in the working directory ([92fa66e](https://github.com/ikari-pl/konCePCja/commit/92fa66e99b300263ea70eadb06186e06011f6f3c))

## [6.2.4](https://github.com/ikari-pl/konCePCja/compare/v6.2.3...v6.2.4) (2026-08-31)


### Bug Fixes

* Windows DPI scaling, config safety, and UI fixes ([#39](https://github.com/ikari-pl/konCePCja/issues/39)) ([e9fe883](https://github.com/ikari-pl/konCePCja/commit/e9fe88385c9c57258693bba4af4c9d29e387e8b4))

## [6.2.3](https://github.com/ikari-pl/konCePCja/compare/v6.2.2...v6.2.3) (2026-08-29)


### Bug Fixes

* **config:** a -O override is one-run intent — never persisted by its own echo ([557c497](https://github.com/ikari-pl/konCePCja/commit/557c49789967628fd7812bd2bd42f63d668d5e14))
* **debug:** conditional breakpoints and watchpoint hits must not lie ([0894b06](https://github.com/ikari-pl/konCePCja/commit/0894b0693ea8e46f1c9ba818e83ed679051a2de6))
* **debug:** harden step-out exit paths and SP wrap ([dbd2356](https://github.com/ikari-pl/konCePCja/commit/dbd2356f1ea195512fb3fd9f6b1dfb26c39241fa))
* **debug:** make `step out` actually stop on the subcycle engine ([d69b512](https://github.com/ikari-pl/konCePCja/commit/d69b51295f99d00caaa64a0bafc7ef698f04df68))
* **debug:** make `step out` actually stop on the subcycle engine ([9aedf4d](https://github.com/ikari-pl/konCePCja/commit/9aedf4dd4943c2f0973412b02bde6bfe67d9beb8))
* **debug:** make the debugger and the restart path tell the truth ([a2749e8](https://github.com/ikari-pl/konCePCja/commit/a2749e87adca6a845c218bc5330b864761b81063))
* **debug:** make the debugger and the restart path tell the truth ([f2b66b3](https://github.com/ikari-pl/konCePCja/commit/f2b66b3c645862fdaee9b2944a33f9a1a531bdf5))
* **debug:** review follow-ups — logical not, PC restore, one function authority ([dd3c5c8](https://github.com/ikari-pl/konCePCja/commit/dd3c5c817b20ca19474d698ea577554b4881914d))
* **debug:** the condition language and probe post-filters must not lie ([fa704f6](https://github.com/ikari-pl/konCePCja/commit/fa704f6ccee6fe73615c12c99def82abf2175d5d))
* **m4:** actually fit the M4 board — the ROM lookup had drifted apart ([0ede93e](https://github.com/ikari-pl/konCePCja/commit/0ede93ebbce9215d4c76f878481bbb8d2f5be262))
* **m4:** actually fit the M4 board — the ROM lookup had drifted apart ([9725f73](https://github.com/ikari-pl/konCePCja/commit/9725f73ebab1ba7bb6c672409e889a213581f78f))
* **m4:** answer commands at coprocessor latency, and blank the whole window while busy ([79ebf64](https://github.com/ikari-pl/konCePCja/commit/79ebf6457cc0b38ed832b2aa36b8ead8ab6ffca0))
* **m4:** fit the host-prepared ROM image, not a fresh read of the file ([d9242e2](https://github.com/ikari-pl/konCePCja/commit/d9242e29f1e0d0ef34ca7f7f13fd6150cb263653))
* **m4:** never splice a dropped command frame onto the next one ([1a32ef2](https://github.com/ikari-pl/konCePCja/commit/1a32ef2fd0c5e96dc52adf69db8b225da059f6f4))
* **review:** address the code review — stale flags, wrong thread, lost audio ([f14a126](https://github.com/ikari-pl/konCePCja/commit/f14a126af204560e6ea6eaf98f7dad5146ab19c5))
* **review:** harden config apply and wait-bp generation edges ([89af327](https://github.com/ikari-pl/konCePCja/commit/89af327c36f6fba6223d01329ca92f14b2934d01))
* **review:** logical not, PC restore on filter-refuse, help/docs parity ([b4eb9da](https://github.com/ikari-pl/konCePCja/commit/b4eb9da313e8747f99eb8e775fae411f47c42932))

## [6.2.2](https://github.com/ikari-pl/konCePCja/compare/v6.2.1...v6.2.2) (2026-08-02)


### Bug Fixes

* **machine:** one guarded path for rebuilding the emulated machine ([4001747](https://github.com/ikari-pl/konCePCja/commit/4001747db09842bcef03b24774e346a779de3632))
* **review:** correct the archive advance, the reset guard's layer, and the stranded confirmation ([7b13f1f](https://github.com/ikari-pl/konCePCja/commit/7b13f1f472ac5c69d973d689cd3b00b953261197))
* **ui,config:** F-cluster confirmations and reachability, plus an example config ([59dbf35](https://github.com/ikari-pl/konCePCja/commit/59dbf352ef6439fb6bb19b1ce4419277f56aaada))
* **ui,docs:** guard the Options restart, and stop the docs misdirecting ([4dc50f9](https://github.com/ikari-pl/konCePCja/commit/4dc50f9d5cd2e0ef5fa80f4168001085f04e506a))
* **ui,docs:** guard the Options restart, and stop the docs misdirecting ([ef917e1](https://github.com/ikari-pl/konCePCja/commit/ef917e1060d73d9d9d3347f5757afe52e0652354))
* **ui:** confirmations, keyboard and feedback in the F-cluster ([23b83eb](https://github.com/ikari-pl/konCePCja/commit/23b83eb1dd55e63c07090c601f02a6cf4ec370fc))
* **ui:** eject from the menus, and confirm a reset that would lose disk edits ([55889da](https://github.com/ikari-pl/konCePCja/commit/55889da6708e199c47e816cc54e8c041bd2a4a83))

## [6.2.1](https://github.com/ikari-pl/konCePCja/compare/v6.2.0...v6.2.1) (2026-07-31)


### Bug Fixes

* **audio:** release the tape line I/O before SDL_Quit ([97ac97b](https://github.com/ikari-pl/konCePCja/commit/97ac97b40726594099bb57bde8fa1a1a8b6c63cc))
* **audio:** release the tape line I/O before SDL_Quit ([7b95e95](https://github.com/ikari-pl/konCePCja/commit/7b95e953bad025ad46a876bfd83941e7c5e1df1f))
* **build:** stop the binary reporting the wrong commit ([d67129a](https://github.com/ikari-pl/konCePCja/commit/d67129abb31971e00be6a590e73f789728091776))
* expansion ROMs, the configured RAM size, and an honest build hash ([80d202c](https://github.com/ikari-pl/konCePCja/commit/80d202cafafb77462e7c0ef167c4be3bc7256593))
* **ram:** fit the RAM size the machine was configured for ([75470fc](https://github.com/ikari-pl/konCePCja/commit/75470fc97766d462754609389ebae1ac0647bab9))
* **rom:** fit expansion ROM slots in the CPC ([b9fbf16](https://github.com/ikari-pl/konCePCja/commit/b9fbf167f4b8d8097d1353cec2f163a5b0ea3169))
* **rom:** fit only the ROM slots the user asked for ([699faba](https://github.com/ikari-pl/konCePCja/commit/699faba39ca27d96c4f5e5a9998bdb339fc5882a))
* **rom:** repoint the host's paging when a fitted ROM is replaced ([9816b4f](https://github.com/ikari-pl/konCePCja/commit/9816b4f3acca608d1de0b9ea21cbb09a497e4190))
* **ui:** a dropped file is never silently ignored ([58dd71a](https://github.com/ikari-pl/konCePCja/commit/58dd71a7fa02636c7217d92a9fcf2cb07fb82917))
* **ui:** a dropped file is never silently ignored ([23aae2f](https://github.com/ikari-pl/konCePCja/commit/23aae2fb03cfbb167a28514d2b1e3b10255f3fe8))
* **ui:** read the drive's medium, not its sector view ([c3c1b7a](https://github.com/ikari-pl/konCePCja/commit/c3c1b7af0f913644f991e693ae09326d7bea6b47))
* **ui:** read the drive's medium, not its sector view ([4d483ce](https://github.com/ikari-pl/konCePCja/commit/4d483ceb035e12e9d1ef99f8f5b10f4aa79b0be8))

## [6.2.0](https://github.com/ikari-pl/konCePCja/compare/v6.1.1...v6.2.0) (2026-07-30)


### Features

* **dnd:** route flux disk images (.hfe/.scp/.a2r) through drag & drop ([bcc62ad](https://github.com/ikari-pl/konCePCja/commit/bcc62ade9db2276e11b731fcd64a91162909e3ce))
* **ipc:** accept flux disk images in `load`, and .ipf/.raw too ([b4e1d2e](https://github.com/ikari-pl/konCePCja/commit/b4e1d2e43a30328ba0c2095be9e6009c8455dc46))
* route flux disk images (.hfe/.scp/.a2r) through every front door ([63db699](https://github.com/ikari-pl/konCePCja/commit/63db699a330df60aaefbd4dd65042556fbc8d3ea))
* **site:** add per-platform downloads and current version to the homepage ([3aa43df](https://github.com/ikari-pl/konCePCja/commit/3aa43df2abce1288435708aff5214c85b17fa53a))
* **site:** add per-platform downloads and the current version to the homepage ([2056d59](https://github.com/ikari-pl/konCePCja/commit/2056d594fe8b03c5bbaf5cc45d8c97164914eeac))
* **ui:** show flux disk images in the drive-A open dialogs ([9866576](https://github.com/ikari-pl/konCePCja/commit/9866576544d56d0fad69af33d05a6c013cf45157))


### Bug Fixes

* **audio:** stop persisting forced sound-off and wire volume/enable at runtime ([322994d](https://github.com/ikari-pl/konCePCja/commit/322994d0bb9450587aa50a487a652ed049c1acce))
* close the review follow-ups from PR [#16](https://github.com/ikari-pl/konCePCja/issues/16) ([e05386d](https://github.com/ikari-pl/konCePCja/commit/e05386dd5ee409f5065a7332e4fdf316b82eafcf))
* close the review follow-ups from PR [#16](https://github.com/ikari-pl/konCePCja/issues/16) (beads-5a8n, wxy6, rbtp) ([ad039ff](https://github.com/ikari-pl/konCePCja/commit/ad039ffb16bc1fa6dc17b10cc7ccac4b71a92508))
* config truncation, silent audio, and the flat PSG scope ([66abcbc](https://github.com/ikari-pl/konCePCja/commit/66abcbce41aab54819aa0f3284659b5d9b7c6a02))
* **config:** save the config file by editing it, not by replacing it ([2f66887](https://github.com/ikari-pl/konCePCja/commit/2f66887b241b968987b6fbe8d1993789edf2cbc0))
* **devtools:** PSG oscilloscope had no writer — waveforms were always flat ([97c90c1](https://github.com/ikari-pl/konCePCja/commit/97c90c1d335b8c5b51f596d7b745563168da02f9))
* **video:** quiesce the Z80 thread before tearing down video on fullscreen toggle ([f39051a](https://github.com/ikari-pl/konCePCja/commit/f39051a7c1b2dcef75b0a3151c6b5cbe0cccd92e))
* **video:** quiesce the Z80 thread before tearing down video on fullscreen toggle ([9c2b455](https://github.com/ikari-pl/konCePCja/commit/9c2b45586d10e064bbb8c6485fdf2eee6799ca24))


### Performance

* **site:** cache release metadata in sessionStorage to reduce API calls ([36042e5](https://github.com/ikari-pl/konCePCja/commit/36042e55464e09ceeb26782bb2f98d2e89f97fa8))

## [6.1.1](https://github.com/ikari-pl/konCePCja/compare/v6.1.0...v6.1.1) (2026-07-30)


### Bug Fixes

* **devtools:** symbol-table crash and ROM-overlay memory flicker ([d714a31](https://github.com/ikari-pl/konCePCja/commit/d714a31626bb893a7bd64218852141b19b20b62a))
* **devtools:** symbol-table crash and ROM-overlay memory flicker ([47cf19e](https://github.com/ikari-pl/konCePCja/commit/47cf19e584934174f44fe4bcb9ed02a2969ef507))
* **profiles:** 6128plus profile selected model 4, which is not a machine ([80e9841](https://github.com/ikari-pl/konCePCja/commit/80e9841b956c56d5406bbda8020971fb1ec811f5))
* **profiles:** 6128plus profile selected model 4, which is not a machine ([8c1e1bb](https://github.com/ikari-pl/konCePCja/commit/8c1e1bb4193dd4dbf4c9298e2934a2c30193c516))

## [6.1.0](https://github.com/ikari-pl/konCePCja/compare/v6.0.1...v6.1.0) (2026-07-25)


### Features

* **ipc:** human-readable 'env' (CP/M vs BASIC) hint in the status bracket ([694bccc](https://github.com/ikari-pl/konCePCja/commit/694bccc5d4378538c61610e490a93e08a514b76f))
* **ipc:** human-readable 'env' (CP/M vs BASIC) hint in the status bracket ([e4ccd31](https://github.com/ikari-pl/konCePCja/commit/e4ccd313a709e8a27db96252eef849dfcba3e127))
* **ipc:** input state readback — 'input state [row]' (Phase 5) ([fb879a3](https://github.com/ikari-pl/konCePCja/commit/fb879a3f1bebf806a71b8fb573818879522abb11))
* **ipc:** input state readback — 'input state [row]' (Phase 5) ([06b1ca4](https://github.com/ikari-pl/konCePCja/commit/06b1ca4395493cfcf94af625d64c442118f659a6))
* **ipc:** key modifiers + hold timing — 'input key [hold=N]' + 'input chord' (Phase 3) ([7460324](https://github.com/ikari-pl/konCePCja/commit/746032494ca1d82103e5d55a69bfd58b8ed463f8))
* **ipc:** key modifiers + hold timing — 'input key [hold=N]' + 'input chord' (Phase 3) ([d36f2b4](https://github.com/ikari-pl/konCePCja/commit/d36f2b40566e8e2a1355f2b8fb472d0111335979))
* **ipc:** light-gun input surface — 'input gun move/trigger' (Phase 2) ([8e545cb](https://github.com/ikari-pl/konCePCja/commit/8e545cba3d8ffd093d4c4ed06df9f4f6e6c2af79))
* **ipc:** light-gun input surface — 'input gun move/trigger' (Phase 2) ([e60e1a2](https://github.com/ikari-pl/konCePCja/commit/e60e1a27d86834653a7f4dd3a1f062a079847363))
* **ipc:** unify 'input type' onto AutoTypeQueue (Phase 4) ([4ff5c75](https://github.com/ikari-pl/konCePCja/commit/4ff5c7546a52aa539bfec4b9cba1f76ac9489cff))
* **ipc:** unify 'input type' onto AutoTypeQueue (Phase 4) ([d242e3e](https://github.com/ikari-pl/konCePCja/commit/d242e3efd8d5e2812e129719f7129753b0b69233))


### Bug Fixes

* **ipc:** 'input type' strips single quotes too (+ gtest) ([4f83f05](https://github.com/ikari-pl/konCePCja/commit/4f83f0520d9ce6aa9aa170488907e8a8b337bf29))
* **ipc:** guard key/joy injection against null CPC.InputMapper ([31c4633](https://github.com/ikari-pl/konCePCja/commit/31c4633d60e6261782275925191d0c41b4ac0aed))
* **ipc:** guard key/joy injection against null CPC.InputMapper (beads-p95s) ([3f04ae8](https://github.com/ikari-pl/konCePCja/commit/3f04ae80f3e24047a541948c5495e7f00bd249d1))
* **ipc:** gun input robustness — config clamp, optional coords, null/UB guards ([8807421](https://github.com/ikari-pl/konCePCja/commit/8807421c8bc5c3850ae3ee404fd21705645dcb64))
* **ipc:** input state — defer name map to non-null InputMapper; buf 256 + 503 ([7605809](https://github.com/ikari-pl/konCePCja/commit/76058096d4d2842fc2c49a680b4b29e234bed268))
* **ipc:** tap_scancode blocks on wait_frame_step_done, not a busy-wait ([f28bdb6](https://github.com/ikari-pl/konCePCja/commit/f28bdb63411c4cc9fcca8ea04f15028ac6cc949a))

## [6.0.1](https://github.com/ikari-pl/konCePCja/compare/v6.0.0...v6.0.1) (2026-07-19)


### Bug Fixes

* **light-gun:** tick the gun under Wake + Fast so the LPEN latch works ([7d9ff86](https://github.com/ikari-pl/konCePCja/commit/7d9ff86c776d53fc0ca8a582d7656e5a558e6c92))
* **light-gun:** tick the gun under Wake + Fast; ci(linux): resolve vendored SDL path ([3fe2dc3](https://github.com/ikari-pl/konCePCja/commit/3fe2dc35f62df3e0e42baac290c7f0e3cb446ad0))

## [6.0.0](https://github.com/ikari-pl/konCePCja/compare/v5.10.0...v6.0.0) (2026-07-16)


### Bug Fixes

* **ci:** portability bugs the rebuilt CI exposed on Linux/GCC and MSVC ([59ef5d4](https://github.com/ikari-pl/konCePCja/commit/59ef5d47ee61b932a793bd982e99a7ed2e53ca58))
* **ci:** the last std::memcmp-without-&lt;cstring&gt; (plotter test) — swept, none remain ([18802cc](https://github.com/ikari-pl/konCePCja/commit/18802cc3763f0e258dc2375ab6d1ee92b1807fac))
* **e2e:** engine=1 parity chain — zip attach, scan-gated autotype, printer port, WAITBREAK; drop the engine flag ([a172ea9](https://github.com/ikari-pl/konCePCja/commit/a172ea9c68f3cebe626b25b53e1ccda7df2f2559))
* **e2e:** engine=1 parity chain — zip attach, scan-gated autotype, printer port, WAITBREAK; drop the engine flag ([c6520f9](https://github.com/ikari-pl/konCePCja/commit/c6520f9bbc9e70cefc2f918189bb0a55a900f2d9))


### Miscellaneous

* release 6.0.0 ([6e9381d](https://github.com/ikari-pl/konCePCja/commit/6e9381d331518be0ef7332cbf60617f7f28687e8))
