CXX ?= g++
AR ?= ar
CXXFLAGS ?= -O2 -std=c++14

SRCS = \
	mimetic/body.cxx \
	mimetic/contentdescription.cxx \
	mimetic/contentdisposition.cxx \
	mimetic/contentid.cxx \
	mimetic/contenttransferencoding.cxx \
	mimetic/contenttype.cxx \
	mimetic/fieldparam.cxx \
	mimetic/header.cxx \
	mimetic/message.cxx \
	mimetic/mimeentity.cxx \
	mimetic/mimeversion.cxx \
	mimetic/strutils.cxx \
	mimetic/utils.cxx \
	mimetic/version.cxx \
	mimetic/codec/base64.cxx \
	mimetic/codec/qp.cxx \
	mimetic/os/file_iterator.cxx \
	mimetic/os/fileop.cxx \
	mimetic/os/mmfile.cxx \
	mimetic/os/stdfile.cxx \
	mimetic/os/utils.cxx \
	mimetic/rfc822/address.cxx \
	mimetic/rfc822/addresslist.cxx \
	mimetic/rfc822/datetime.cxx \
	mimetic/rfc822/field.cxx \
	mimetic/rfc822/fieldvalue.cxx \
	mimetic/rfc822/group.cxx \
	mimetic/rfc822/header.cxx \
	mimetic/rfc822/mailbox.cxx \
	mimetic/rfc822/mailboxlist.cxx \
	mimetic/rfc822/message.cxx \
	mimetic/rfc822/messageid.cxx

OBJS = $(SRCS:.cxx=.o)

all: libmimetic.a

%.o: %.cxx
	$(CXX) $(CXXFLAGS) -I. -DNDEBUG -DHAVE_MIMETIC_CONFIG -w -c $< -o $@

libmimetic.a: $(OBJS)
	$(AR) rcs $@ $^

clean:
	rm -f $(OBJS) libmimetic.a

.PHONY: all clean
