#!/usr/bin/env perl
use strict;
use warnings;
use Getopt::Long;

# Filesystem constants (from src/fs/defines.h)
use constant {
    BLOCK_SIZE => 512,
    INODE_NUM_DIRECT => 12,
    FILE_NAME_MAX_LENGTH => 14,
    
    # Inode types
    INODE_INVALID => 0,
    INODE_DIRECTORY => 1,
    INODE_REGULAR => 2,
    INODE_DEVICE => 3,
};

my $verbose = 0;
my $show_superblock = 0;
my $show_inodes = 0;
my $show_root = 0;
my $list_files = 0;
my $dump_inode;
my $help = 0;

GetOptions(
    'verbose|v' => \$verbose,
    'superblock|s' => \$show_superblock,
    'inodes|i' => \$show_inodes,
    'root|r' => \$show_root,
    'list|l' => \$list_files,
    'dump=i' => \$dump_inode,
    'help|h' => \$help,
) or die "Error in command line arguments\n";

if ($help || @ARGV == 0) {
    print_usage();
    exit(0);
}

my $image_file = $ARGV[0];

unless (-f $image_file) {
    die "Error: File '$image_file' not found\n";
}

open(my $fh, '<:raw', $image_file) or die "Cannot open $image_file: $!\n";

# Read and parse superblock
my $sb = read_superblock($fh);

if ($show_superblock) {
    print_superblock($sb);
}

if ($show_inodes) {
    print_all_inodes($fh, $sb);
}

if ($show_root || $list_files) {
    my $root_inode = read_inode($fh, $sb, 1);
    print_inode_info($root_inode, 1) if $show_root;
    list_directory($fh, $sb, $root_inode, 1, "/") if $list_files;
}

if (defined $dump_inode) {
    my $inode = read_inode($fh, $sb, $dump_inode);
    print_inode_info($inode, $dump_inode);
    
    if ($inode->{type} == INODE_DIRECTORY) {
        print "\nDirectory contents:\n";
        list_directory($fh, $sb, $inode, $dump_inode, "[inode $dump_inode]");
    } elsif ($inode->{type} == INODE_REGULAR) {
        print "\nFile data (first 512 bytes):\n";
        my $data = read_inode_data($fh, $sb, $inode, 0, 512);
        hexdump($data);
    }
}

# Default: show summary
unless ($show_superblock || $show_inodes || $show_root || $list_files || defined $dump_inode) {
    print "=== Filesystem Summary ===\n";
    print_superblock($sb);
    print "\n";
    
    my $root_inode = read_inode($fh, $sb, 1);
    print "Root inode:\n";
    print_inode_info($root_inode, 1);
    
    if ($root_inode->{type} == INODE_DIRECTORY) {
        print "\nRoot directory contents:\n";
        list_directory($fh, $sb, $root_inode, 1, "/");
    } else {
        print "\nWARNING: Root inode is not a directory!\n";
    }
}

close($fh);

# ============= Subroutines =============

sub print_usage {
    print <<'EOF';
Usage: fs.pl [options] <fs.img>

Options:
    -s, --superblock     Show superblock information
    -i, --inodes         Show all inodes
    -r, --root           Show root inode details
    -l, --list           List files in root directory
    --dump=N             Dump details for inode N
    -v, --verbose        Verbose output
    -h, --help           Show this help

Examples:
    fs.pl fs.img                    # Show summary
    fs.pl -l fs.img                 # List root directory
    fs.pl --dump=2 fs.img           # Dump inode #2
    fs.pl -s -r fs.img              # Show superblock and root inode

EOF
}

sub read_superblock {
    my ($fh) = @_;
    
    seek($fh, BLOCK_SIZE, 0) or die "Cannot seek: $!\n";
    
    my $data;
    read($fh, $data, 28) or die "Cannot read superblock: $!\n";
    
    my ($num_blocks, $num_data_blocks, $num_inodes, $num_log_blocks,
        $log_start, $inode_start, $bitmap_start) = unpack('V7', $data);
    
    return {
        num_blocks => $num_blocks,
        num_data_blocks => $num_data_blocks,
        num_inodes => $num_inodes,
        num_log_blocks => $num_log_blocks,
        log_start => $log_start,
        inode_start => $inode_start,
        bitmap_start => $bitmap_start,
    };
}

sub print_superblock {
    my ($sb) = @_;
    
    print "=== Superblock ===\n";
    printf "  Total blocks:      %u\n", $sb->{num_blocks};
    printf "  Data blocks:       %u\n", $sb->{num_data_blocks};
    printf "  Inodes:            %u\n", $sb->{num_inodes};
    printf "  Log blocks:        %u\n", $sb->{num_log_blocks};
    printf "  Log start:         %u\n", $sb->{log_start};
    printf "  Inode start:       %u\n", $sb->{inode_start};
    printf "  Bitmap start:      %u\n", $sb->{bitmap_start};
}

sub read_inode {
    my ($fh, $sb, $inode_no) = @_;
    
    my $inodes_per_block = BLOCK_SIZE / 64;  # Each inode is 64 bytes
    my $block_no = $sb->{inode_start} + int($inode_no / $inodes_per_block);
    my $offset_in_block = ($inode_no % $inodes_per_block) * 64;
    
    seek($fh, $block_no * BLOCK_SIZE + $offset_in_block, 0) or die "Cannot seek: $!\n";
    
    my $data;
    read($fh, $data, 64) or die "Cannot read inode: $!\n";
    
    # Correct unpacking: type(v), major(v), minor(v), num_links(v), num_bytes(V), addrs[12](V), indirect(V)
    my ($type, $major, $minor, $num_links, $num_bytes, @rest) = 
        unpack('vvvvV' . ('V' x INODE_NUM_DIRECT) . 'V', $data);
    
    my @addrs = @rest[0 .. INODE_NUM_DIRECT - 1];
    my $indirect = $rest[INODE_NUM_DIRECT];
    
    return {
        type => $type,
        major => $major,
        minor => $minor,
        num_links => $num_links,
        num_bytes => $num_bytes,
        addrs => \@addrs,
        indirect => $indirect,
    };
}

sub print_inode_info {
    my ($inode, $inode_no) = @_;
    
    my %type_names = (
        INODE_INVALID() => 'INVALID',
        INODE_DIRECTORY() => 'DIRECTORY',
        INODE_REGULAR() => 'REGULAR',
        INODE_DEVICE() => 'DEVICE',
    );
    
    printf "  Inode #%u:\n", $inode_no;
    printf "    Type:       %s (%u)\n", $type_names{$inode->{type}} // 'UNKNOWN', $inode->{type};
    printf "    Links:      %u\n", $inode->{num_links};
    printf "    Size:       %u bytes\n", $inode->{num_bytes};
    
    if ($verbose) {
        printf "    Major:      %u\n", $inode->{major};
        printf "    Minor:      %u\n", $inode->{minor};
        print  "    Direct blocks: ";
        for my $i (0 .. INODE_NUM_DIRECT - 1) {
            printf "%u ", $inode->{addrs}[$i] if $inode->{addrs}[$i];
        }
        print "\n";
        printf "    Indirect:   %u\n", $inode->{indirect};
    }
}

sub read_inode_data {
    my ($fh, $sb, $inode, $offset, $count) = @_;
    
    return '' if $offset >= $inode->{num_bytes};
    $count = $inode->{num_bytes} - $offset if $offset + $count > $inode->{num_bytes};
    
    my $data = '';
    my $cur = $offset;
    my $end = $offset + $count;
    
    while ($cur < $end) {
        my $block_idx;
        my $block_no;
        
        if ($cur < BLOCK_SIZE * INODE_NUM_DIRECT) {
            $block_idx = int($cur / BLOCK_SIZE);
            $block_no = $inode->{addrs}[$block_idx];
        } else {
            # Handle indirect blocks (simplified)
            last;
        }
        
        last unless $block_no;
        
        my $offset_in_block = $cur % BLOCK_SIZE;
        my $to_read = BLOCK_SIZE - $offset_in_block;
        $to_read = $end - $cur if $to_read > $end - $cur;
        
        seek($fh, $block_no * BLOCK_SIZE + $offset_in_block, 0);
        my $chunk;
        read($fh, $chunk, $to_read);
        $data .= $chunk;
        $cur += $to_read;
    }
    
    return $data;
}

sub list_directory {
    my ($fh, $sb, $inode, $inode_no, $path) = @_;
    
    return unless $inode->{type} == INODE_DIRECTORY;
    
    my $data = read_inode_data($fh, $sb, $inode, 0, $inode->{num_bytes});
    my $dirent_size = 16;  # 2 bytes inode_no + 14 bytes name
    
    printf "\n%-15s %6s  %s\n", "Name", "Inode", "Type";
    print "-" x 40, "\n";
    
    for (my $i = 0; $i < length($data); $i += $dirent_size) {
        my $entry = substr($data, $i, $dirent_size);
        my ($ino, $name) = unpack('va14', $entry);
        
        next unless $ino;  # Skip empty entries
        
        $name =~ s/\0.*//;  # Trim at null terminator
        
        my $entry_inode = read_inode($fh, $sb, $ino);
        my %type_chars = (
            INODE_DIRECTORY() => 'd',
            INODE_REGULAR() => 'f',
            INODE_DEVICE() => 'c',
            INODE_INVALID() => '?',
        );
        
        printf "%-15s %6u  %s (%u bytes)\n", 
            $name, $ino, 
            $type_chars{$entry_inode->{type}} // '?',
            $entry_inode->{num_bytes};
    }
}

sub print_all_inodes {
    my ($fh, $sb) = @_;
    
    print "\n=== All Inodes ===\n";
    for my $i (1 .. $sb->{num_inodes} - 1) {
        my $inode = read_inode($fh, $sb, $i);
        next if $inode->{type} == INODE_INVALID;
        print_inode_info($inode, $i);
    }
}

sub hexdump {
    my ($data) = @_;
    
    for (my $i = 0; $i < length($data); $i += 16) {
        printf "%08x  ", $i;
        
        my $chunk = substr($data, $i, 16);
        for my $j (0 .. 15) {
            if ($j < length($chunk)) {
                printf "%02x ", ord(substr($chunk, $j, 1));
            } else {
                print "   ";
            }
            print " " if $j == 7;
        }
        
        print " |";
        for my $j (0 .. length($chunk) - 1) {
            my $c = substr($chunk, $j, 1);
            print ($c =~ /[\x20-\x7e]/ ? $c : '.');
        }
        print "|\n";
    }
}