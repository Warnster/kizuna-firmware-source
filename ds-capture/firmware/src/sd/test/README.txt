Host test of the SD card command handlers (E3/E4/E5/F6) in ../../ntrCardRomGameSd.cpp, Kizuna capture build.
Random reads and writes like Pico Loader's patches issue them, against a fake SD card and a main loop that runs
late or not at all between commands. Checks: no __breakpoint(), every sector delivered is the right one, every
write stores the data the DS sent.

  mkdir -p /tmp/sdt/src && cp ../../ntrCardRomGameSd.cpp /tmp/sdt/src/sd_under_test.cpp && cp stub/*.h /tmp/sdt/src/
  c++ -std=c++17 -O1 -w -DKZ_CAPTURE -I/tmp/sdt/src -o /tmp/sdt/t sdcmd_host_test.cpp /tmp/sdt/src/sd_under_test.cpp
  /tmp/sdt/t 50        # argument: % of gaps in which the main loop does not run at all (-1 = always runs)

Without -DKZ_CAPTURE (the stock logic) the test stops at the first __breakpoint() or wrong sector.
