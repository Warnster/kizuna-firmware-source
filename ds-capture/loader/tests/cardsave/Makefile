# Host test for the loader's card save setup (#154). Builds the loader's own FatFs and CardSaveFile.cpp natively.
SRC := ../../arm7/source
CC ?= cc
CXX ?= c++
FLAGS := -O1 -g -I$(SRC) -I$(SRC)/fat -Wno-everything
OUT := build

all: test

$(OUT)/test_cardsave: test_cardsave.cpp $(SRC)/loader/CardSaveFile.cpp $(SRC)/loader/CardSaveFile.h \
		$(SRC)/fat/ff.c $(SRC)/fat/ffunicode.c $(SRC)/fat/ffsystem.c $(SRC)/fat/ffconf.h
	mkdir -p $(OUT)
	$(CC) $(FLAGS) -c $(SRC)/fat/ff.c -o $(OUT)/ff.o
	$(CC) $(FLAGS) -c $(SRC)/fat/ffunicode.c -o $(OUT)/ffunicode.o
	$(CC) $(FLAGS) -c $(SRC)/fat/ffsystem.c -o $(OUT)/ffsystem.o
	$(CXX) $(FLAGS) -std=c++17 test_cardsave.cpp $(SRC)/loader/CardSaveFile.cpp \
		$(OUT)/ff.o $(OUT)/ffunicode.o $(OUT)/ffsystem.o -o $@

test: $(OUT)/test_cardsave
	cd $(OUT) && ./test_cardsave

clean:
	rm -rf $(OUT)

.PHONY: all test clean
