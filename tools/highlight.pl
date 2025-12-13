#!/usr/bin/env perl
use strict;
use warnings;
use File::Basename qw(dirname);
use Cwd qw(abs_path);
use Term::ANSIColor;

#----------------------------------------
# Locate configuration file
#----------------------------------------
my $script_dir = dirname(abs_path($0));
my $config_file = "$script_dir/highlight.conf";

#----------------------------------------
# Read configuration
#----------------------------------------
my %rules;
if (open my $fh, '<', $config_file) {
    while (<$fh>) {
        chomp;
        next if /^\s*#/ || /^\s*$/;   # Skip comments and blank lines
        my ($keyword, $color, $bold) = split /\s+/, $_;
        next unless defined $keyword and defined $color;
        $rules{$keyword} = {
            color => $color,
            bold  => (defined $bold && $bold =~ /^(1|true|yes|on)$/i) ? 1 : 0,
        };
    }
    close $fh;
} else {
    die "Cannot read configuration file: $config_file\n";
}

#----------------------------------------
# Check command argument
#----------------------------------------
if (!@ARGV) {
    die "Usage: perl highlight.pl <command>\n";
}

#----------------------------------------
# Run command and process output
#----------------------------------------
my $cmd = join(' ', @ARGV);
open my $pipe, '-|', $cmd or die "Cannot execute $cmd: $!\n";

while (my $line = <$pipe>) {
    chomp $line;
    my $highlighted = 0;
    my $style = '';

    for my $kw (keys %rules) {
        if (index($line, $kw) != -1) { # keyword found in line
            my $rule = $rules{$kw};
            $style = $rule->{color};
            $style = 'bold $style' if $rule->{bold};
            $highlighted = 1;
            last; # only apply first matching rule
        }
    }

    if ($highlighted) {
        print color($style), $line, color('reset'), "\n";
    } else {
        print "$line\n";
    }
}

close $pipe;
exit 0;
