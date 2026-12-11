set(LIB
	util
	math
  binding
  lz4
)

set(SRC
  PUBLIC serial.h
  PUBLIC binfile.h
  PUBLIC compress.h
  PUBLIC bytes.h
  PUBLIC record.h
  PUBLIC record_value.h
  serial.cc
  compress.cc
  record/type.cc
  record/read_write.cc
  record/value.cc
  record/match.cc
)

lt_add_library(io "${SRC}" "${LIB}" STATIC)

