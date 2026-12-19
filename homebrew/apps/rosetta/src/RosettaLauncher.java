/* SPDX-License-Identifier: MIT */
public final class RosettaLauncher extends HomebrewMIDlet {
    protected String applicationName() { return "Rosetta DOS"; }
    protected String[] instructions(int inputLayout) {
        return new String[] {"Experimental interpreter; no JIT",
            "Place COMMAND.COM in E:\\ROSETTA\\", "Soft left: keyboard; soft right: rotate",
            "Hold *: text view; tap *: asterisk",
            "Close keyboard for arrows; S=space, _=underscore",
            "Optional A.IMG in the same folder", "C: directory search is not available",
            "Use EXIT to return"};
    }
}
