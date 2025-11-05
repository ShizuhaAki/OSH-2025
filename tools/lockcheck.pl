#!/usr/bin/env perl
use strict;
use warnings;
use File::Find;
use File::Basename;

# ------------------------------------------------------------
# 主程序入口
# ------------------------------------------------------------
@ARGV or die "Usage: $0 <file_or_dir> [more ...]\n";

my @targets;
for my $path (@ARGV) {
    if (-d $path) {
        find(
            { wanted => sub {
                  return unless -f $_;
                  return unless /\.c$/;
                  push @targets, $File::Find::name;
              },
              no_chdir => 1
            },
            $path
        );
    } elsif (-f $path) {
        push @targets, $path;
    } else {
        warn "Skipping $path (not found)\n";
    }
}

for my $file (@targets) {
    analyze_file($file);
}

# ------------------------------------------------------------
# 分析单个文件
# ------------------------------------------------------------
sub analyze_file {
    my ($file) = @_;
    open my $fh, '<', $file or do {
        warn "Cannot open $file: $!\n";
        return;
    };
    my @lines = <$fh>;
    close $fh;

    my %acquires;
    my %releases;
    my $depth = 0;

    # 记录每一行的深度，便于函数边界判断
    my @depth_at_line;

    for my $i (0 .. $#lines) {
        my $line = $lines[$i];

        # 删除注释（简化干扰）
        $line =~ s{//.*$}{};      # 行注释
        $line =~ s{/\*.*?\*/}{}g; # 简单块注释（同一行）

        my $current_depth = $depth;
        $depth_at_line[$i] = $current_depth;

        if ($line =~ /\bacquire_([A-Za-z0-9_]+)/) {
            push @{ $acquires{$1} }, { line => $i + 1, depth => $current_depth };
        }
        if ($line =~ /\brelease_([A-Za-z0-9_]+)/) {
            push @{ $releases{$1} }, { line => $i + 1, depth => $current_depth };
        }

        # 在行尾更新层级
        my $opens  = () = $line =~ /\{/g;
        my $closes = () = $line =~ /\}/g;
        $depth += $opens - $closes;
        $depth = 0 if $depth < 0;  # 防御性保护
    }

    # -------------------------------
    # 分析 acquire 与 release 配对
    # -------------------------------
    my $any = 0;
    foreach my $lock (sort keys %acquires) {
        $any = 1;
        for my $acq (@{ $acquires{$lock} }) {
            print "$file: acquire_$lock on line $acq->{line}\n";

            my @candidates;
            for my $rel (@{ $releases{$lock} // [] }) {
                next if $rel->{line} <= $acq->{line};

                # 检查中间是否越过函数边界
                my $crosses_zero = 0;
                for my $j ($acq->{line} - 1 .. $rel->{line} - 1) {
                    if (defined $depth_at_line[$j] && $depth_at_line[$j] == 0 && $j > $acq->{line} - 1) {
                        $crosses_zero = 1;
                        last;
                    }
                }
                next if $crosses_zero;  # 跳过跨函数 release

                push @candidates, $rel;
            }

            if (!@candidates) {
                print "   warning: no possible release I can find, please recheck\n\n";
                next;
            }
            my $haswillbe = 0;
            for my $rel (@candidates) {
                my $msg;
                if ($rel->{depth} == $acq->{depth}) {
                    $msg = "will be";
                    $haswillbe = 1;
                } elsif (abs($rel->{depth} - $acq->{depth}) <= 1) {
                    $msg = "might be";
                } else {
                    $msg = "might be (different scope)";
                }
                printf "   %s: released on line %d\n", $msg, $rel->{line};
            }
            print "\n";
        }
    }

    # -------------------------------
    # 检查孤立 release
    # -------------------------------
    foreach my $lock (sort keys %releases) {
        next if $acquires{$lock};
        $any = 1;
        for my $rel (@{ $releases{$lock} }) {
            print "$file: release_$lock on line $rel->{line}\n";
            print "   warning: no prior acquire found\n\n";
        }
    }

    print "---\n\n" if $any;
}
