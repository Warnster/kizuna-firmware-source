Card bus simulation: late card interrupts against the real SD command handlers (build-s11 fixes C and D).

late_host_test.cpp models the DS's card bus, the ntr_card PIO program (all 24 steps, fifos, autopush/autopull,
TXSTALL and RXSTALL), DMA channel 0 (to the bus), DMA channel 1 (the payload from the bus, s13, #66) with its DMA_IRQ_0, and core 0 taking the card interrupt with a latency that is sometimes long (0.65-6.5 us). The
handlers are the real ntrCardRomGameSd.cpp and ntrCardRomGameNoScramble.c; ntrCardIrq.S's dispatch and payload path and
ntrCardRomGameR4.cpp's R4 dummy are rewritten in C. The DS reads and writes SD sectors like the Kizuna player.

  ./run.sh            # builds against this tree, prints the binary's path
  ./run.sh 060a096    # the same against build-s10's handlers, for comparison
  SIM late_per_mille player_rules seed ops writes unknown_per_mille gap_cycles
    player_rules: 0 = old player; 1 = E4 ready only if == 1, an all-FF sector read again by restarting the read;
                  2 = FF re-read only; 3 = strict E4 only; 4 = strict E4 + kizuna-gbavm #51 as built (FF sectors
                  re-read one by one after the batch until two reads agree); 5 = the fixed loader (#74): strict
                  E4, every sector read on its own until two reads agree (four if all FF), every write read back
                  and written again until it matches. 0 is also the stock DSpico DLDI driver (E4 != 0 is ready)
    gap_cycles: ROMCTRL latency1 gap before the data, in 125 MHz cycles (960 = 0x20 clocks, kizuna-gbavm PR #57)

Results, 22 Dec (1500 operations, about 6,800 sectors; seeds 1-4; 20/1000 card interrupts late; wrong sectors):

                                         s10 (060a096)   s11 (28dd5c9)   s12
  gap 960, #51 player (rules 4)              11-27         250-367          0      PASS
  same, with writes                          3-28, 3 stuck 187-268          0      (TORN writes in all three, #66)
  gap 960, strict E4 only (rules 3)          20-50         359-490        14-33
  no gap, #51 player (rules 4)               12-35         320-425         0-1
  no gap, strict + restart re-read (1)      268-331           0             0      PASS
  old player (rules 0)                    1,056-1,096     734-836       412-477
  0 late, 20/1000 unknown commands        bus off, hang   PASS (23-38)   PASS

s11 dropped every answer whose handler started after the command had ended, even when the DS had set a gap before
the data and the answer would still have gone out right, and it did not move on after a dropped E5, so a player that
re-reads FF sectors one by one (#51) got the read one sector out of step. s12 drops only when the DS is really
clocking data or the command is over, and a dropped E5 moves on as if sent. Torn writes are F6 payloads whose
interrupt was more than ~2.5 us late: the PIO stalls on a full receive fifo, misses bytes, and the sector is written
damaged with no error to the DS (issue #66, not fixed). Not modelled: a handler that starts in time but runs long.

Loader / DLDI (#74), no gap (the DLDI polls with latency1 0), 20/1000 late, seeds 1-4, wrong sectors / read:

                                         s10 (060a096)   s11 (28dd5c9)   s12
  stock DLDI (rules 0), reads only        1,056-1,096       734-836       412-477
  strict E4 only (rules 3), reads only      268-331         499-573       159-177
  fixed loader (rules 5), reads only           0               0             0
  fixed loader, with writes               0-1, hangs      206-309       97-294   (reads of sectors torn by #66)

TORN counts torn write events; BAD the sectors still damaged on the card at the end (a later good write repairs one).
With 2% of interrupts late, about 80% of 512-byte writes tear: 128 payload interrupts, any one more than ~2.4 us late
overflows the 4-word receive fifo (#66). Reading back and writing again does not win against that rate; writes need
the payload taken without per-word interrupts (DMA) in the firmware.

s13 (#66): the payload by DMA. Writes on, 20/1000 late, seeds 1-8, 1500 operations; writes torn / sectors left damaged
on the card at the end / rxst / runs hung:

                                     s10 (060a096)            s12 (0846cc8)              s13
  fixed loader (rules 5), no gap   222 of 274, 15, 8 hung   6090 of 7404, 268, 2 hung   70 of 1884, 0, rxst 35, none
  stock DLDI (rules 0), no gap     1315 of 1787, 1051       1309 of 1754, 1028          67 of 1857, 50, rxst 35
  strict E4 (rules 3), no gap      407 of 491, 358, 8 hung  1440 of 1755, 1089          64 of 1716, 52, rxst 27
  #51 player (rules 4), gap 960    1009 of 1204, 815, 6 hung 1529 of 1868, 1158         5 of 1732, 4, rxst 1

What is left: the interrupt for the F6's second command word starts the DMA, and if it is more than ~2.4 us late the
fifo has already overflowed (one interrupt per write instead of 128). A gap before the data hides most of that. rxst
was nonzero in every run that tore a write; one stall can damage more than one write before the bus is back in step.
Reads, unknown commands: as s12. (rxst is printed only by builds that have the counter.)

