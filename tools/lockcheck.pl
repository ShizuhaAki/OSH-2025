#!/usr/bin/env perl
use strict;
use warnings;
use File::Find;
use File::Basename;

# 获取命令行参数
my $root = shift @ARGV or die "Usage: $0 <directory>\n";

my @c_files;
find(
    sub {
        return unless -f $_;
        return unless /\.c$/;
        push @c_files, $File::Find::name;
    },
    $root
);

foreach my $file (@c_files) {
    check_file($file);
}

sub check_file {
    my ($path) = @_;
    open my $fh, '<', $path or do {
        warn "Cannot open $path: $!\n";
        return;
    };
    local $/ = undef;
    my $code = <$fh>;
    close $fh;

    # 删除注释，避免干扰
    $code =~ s{//.*?$}{}mg;
    $code =~ s{/\*.*?\*/}{}sg;

    # 提取函数定义
    while ($code =~ /
        ([\w\s\*]+?)              # 返回类型
        \b(\w+)\s*                # 函数名
        \([^;{]*\)\s*             # 参数列表
        \{                        # 左花括号
    /gx) {
        my $func_name = $2;
        next if $func_name eq "if";
        my $start = pos($code);
        my $body = extract_function_body(substr($code, $start));
        next unless defined $body;

        my %count;
        while ($body =~ /\b(acquire|release)_([A-Za-z0-9_]+)\b/g) {
            my ($type, $key) = ($1, $2);
            $count{$key}{$type}++;
        }

        my @problems;
        for my $key (keys %count) {
            my $a = $count{$key}{acquire} // 0;
            my $r = $count{$key}{release} // 0;
            if ($a != $r) {
                push @problems, sprintf "%s: acquire=%d, release=%d", $key, $a, $r;
            }
        }

        if (@problems) {
            print "In file $path, function $func_name:\n";
            print "  " . join("\n  ", @problems) . "\n\n";
        }
    }
}

# 从当前位置提取完整函数体，匹配花括号平衡
sub extract_function_body {
    my ($text) = @_;
    my $depth = 1;
    my $body = '';
    for (my $i = 0; $i < length($text); $i++) {
        my $ch = substr($text, $i, 1);
        $body .= $ch;
        if ($ch eq '{') {
            $depth++;
        } elsif ($ch eq '}') {
            $depth--;
            last if $depth == 0;
        }
    }
    return $depth == 0 ? $body : undef;
}
