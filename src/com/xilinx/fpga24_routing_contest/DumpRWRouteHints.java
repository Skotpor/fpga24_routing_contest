/*
 * Copyright (C) 2024, Advanced Micro Devices, Inc.  All rights reserved.
 *
 * Author: Codex
 *
 * SPDX-License-Identifier: MIT
 *
 */

package com.xilinx.fpga24_routing_contest;

import com.xilinx.rapidwright.device.Device;
import com.xilinx.rapidwright.device.Tile;

import java.io.BufferedWriter;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.Arrays;

public class DumpRWRouteHints {
    private static void writeArray(BufferedWriter writer, String key, int[] values)
            throws IOException {
        writer.write(key);
        writer.write('=');
        for (int i = 0; i < values.length; i++) {
            if (i > 0) {
                writer.write(',');
            }
            writer.write(Integer.toString(values[i]));
        }
        writer.newLine();
    }

    public static void main(String[] args) throws IOException {
        if (args.length < 1 || args.length > 2) {
            System.err.println("USAGE: <output.txt> [deviceName]");
            System.exit(1);
        }

        String outputPath = args[0];
        String deviceName = (args.length > 1) ? args[1] : "xcvu3p";

        Device device = Device.getDevice(deviceName);
        int rows = device.getRows();
        int maxIntY = rows - 1;
        int[] intYToSlr = new int[rows];

        Tile[][] intTiles = device.getTilesByRootName("INT");
        for (int y = 0; y < intTiles.length && y < intYToSlr.length; y++) {
            Tile[] row = intTiles[y];
            if (row == null) {
                continue;
            }
            for (Tile tile : row) {
                if (tile != null) {
                    intYToSlr[y] = tile.getSLR().getId();
                    break;
                }
            }
        }

        int maxColumns = device.getColumns();
        int[] nextLagunaColumn = new int[maxColumns];
        int[] prevLagunaColumn = new int[maxColumns];
        Arrays.fill(nextLagunaColumn, Integer.MAX_VALUE);
        Arrays.fill(prevLagunaColumn, Integer.MIN_VALUE);

        Tile[][] lagunaTiles = device.getTilesByRootName("LAG_LAG");
        if (lagunaTiles != null) {
            for (int y = 0; y < lagunaTiles.length; y++) {
                Tile[] row = lagunaTiles[y];
                if (row == null) {
                    continue;
                }
                for (int x = 0; x < row.length; x++) {
                    Tile tile = row[x];
                    if (tile == null) {
                        continue;
                    }
                    if (nextLagunaColumn[x] == Integer.MAX_VALUE) {
                        int intTileXCoordinate = x + 1;
                        for (int i = intTileXCoordinate; i >= 0; i--) {
                            if (nextLagunaColumn[i] != Integer.MAX_VALUE) {
                                break;
                            }
                            nextLagunaColumn[i] = intTileXCoordinate;
                        }
                        for (int i = intTileXCoordinate; i < prevLagunaColumn.length; i++) {
                            prevLagunaColumn[i] = intTileXCoordinate;
                        }
                    }
                }
            }
        }

        try (BufferedWriter writer =
                     Files.newBufferedWriter(Paths.get(outputPath), StandardCharsets.US_ASCII)) {
            writer.write("maxIntY=" + maxIntY);
            writer.newLine();
            writeArray(writer, "intYToSlr", intYToSlr);
            writeArray(writer, "nextLagunaColumn", nextLagunaColumn);
            writeArray(writer, "prevLagunaColumn", prevLagunaColumn);
            writer.write("sllLength=60");
            writer.newLine();
        }
    }
}
