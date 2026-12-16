#!/usr/bin/perl
# Usage: shorten-frames.pl folded.txt > short.folded   (then flamegraph.pl / difffolded.pl)
# shorten C++ frames in folded stacks: drop argument lists and template args
while(<>){
  chomp; my ($st,$n) = /^(.*) (\d+)$/ or next;
  my @f = split /;/, $st;
  for (@f) {
    s/\(anonymous namespace\)::/anon::/g;
    1 while s/<(?:[^<>]*)>//g;
    1 while s/\((?:[^()]*)\)(?=( const)?(::|$|\s|\[))//g;
    s/\{lambda\}/{λ}/g; s/ const$//; s/^\(anonymous namespace\)::/anon::/;
    s/\(anonymous namespace\)::/anon::/g;
  }
  # collapse leading process boilerplate
  my $s = join ';', @f; $s =~ s/^_start;__libc_start_main\@\@GLIBC_2.34;__libc_start_call_main;//;
  $c{$s}+=$n;
}
print "$_ $c{$_}\n" for sort keys %c;
