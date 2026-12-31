Feature: Install complete releases through the CLI launcher
  Players explicitly choose a channel or snapshot and an installation directory.
  The launcher verifies selected objects and builds their declared destinations.

  Background:
    Given a launcher release containing a loose file and an archived asset

  Scenario: Install a local snapshot into its declared destinations
    When I install the launcher snapshot from a local file
    Then the launcher installs the selected loose and archived bytes
    And the launcher creates the declared empty archive
    And the launcher keeps its state in .launcher inside the installation

  Scenario: Override, repair and restore files in their original locations
    When I install two overlays replacing the same archived asset
    Then the last overlay wins inside the original archive
    When I damage the overlay addition and repair with both overlays
    Then the last overlay wins inside the original archive
    When I install the launcher snapshot from a local file
    Then the launcher installs the selected loose and archived bytes
    And the overlay addition is removed

  Scenario: Trace a missing exact version across file repositories
    When I install with logging and two empty file repositories
    Then the launcher log identifies the missing version after both probes
    And the launcher reports the failure separately on stderr

  Scenario: Reset the default log at launcher startup
    When I start the launcher twice with its default log
    Then the default launcher log contains only the latest session

  Scenario: Install through a directory link selected by the player
    When I install the launcher snapshot through a linked install path
    Then the launcher installs the selected loose and archived bytes
    And the launcher can update the same installation by its resolved path

  Scenario: Install through a link to a directory inside the installation
    Given the launcher archive directory is linked inside the installation
    When I install the launcher snapshot from a local file
    Then the launcher installs the selected loose and archived bytes
    And the launcher creates the declared empty archive
    And the archive directory still links to the selected target

  Scenario: Resolve a channel over HTTP
    When I install the launcher channel over HTTP
    Then the launcher installs the selected loose and archived bytes

  Scenario: Install over an existing game and switch channels
    Given an unmanaged game executable in the installation folder
    When I install the launcher channel over HTTP
    Then the launcher installs the selected loose and archived bytes
    When I install another channel with its own file repository
    Then the other channel replaces the adopted installation

  @retained_hogg
  Scenario: Switch back to an installed channel while disconnected
    Given I have installed two indexed channels using the default options
    When I switch back to the first channel after disconnecting the servers
    Then the launcher installs the selected loose and archived bytes

  @retained_hogg
  Scenario: Switch channels after restoring an older HOGG from backup
    Given I restored the first channel's HOGG over the second channel's HOGG
    When I update the second channel
    Then the HOGG contains the original and appended assets
    When I switch to the first channel online
    Then the launcher installs the selected loose and archived bytes
    When I return to the second channel offline
    Then the HOGG contains the original and appended assets

  @retained_hogg
  Scenario: Leave a restored HOGG untouched when recovery is disabled
    Given I restored the first channel's HOGG over the second channel's HOGG
    When I update the second channel with view recovery disabled
    Then the launcher reports a conflict and preserves the restored HOGG

  Scenario: Install a named snapshot from a local launcher index
    When I install the indexed launcher snapshot from a local index
    Then the launcher installs the selected loose and archived bytes

  Scenario: List and install a named channel from an HTTP launcher index
    When I list and install the indexed launcher channel over HTTP
    Then the launcher installs the selected loose and archived bytes

  Scenario: Combine the selected channel and file repositories across indexes
    When I install the first indexed channel using a second index's repository
    Then the launcher installs the selected loose and archived bytes

  Scenario: Defer consumption of channel display declarations
    Given the launcher channel declares literal and remote display content
    When I install the launcher channel over HTTP
    Then the launcher installs the selected loose and archived bytes
    And the launcher does not display channel presentation content

  Scenario: Use a downloaded snapshot with an arbitrary filename
    When I install a renamed copy of the launcher snapshot
    Then the launcher installs the selected loose and archived bytes

  Scenario: Reject a corrupt object before installing its bytes
    Given the launcher release's loose object is corrupt
    When I install the launcher snapshot from a local file
    Then the launcher reports an integrity failure without success output
    And the corrupt loose file has not been installed

  Scenario: Repeat an explicit installation without repository access
    When I install the launcher snapshot from a local file
    And I install that launcher snapshot again without repository roots
    Then the launcher installs the selected loose and archived bytes
    And the launcher leaves the accepted inventory untouched

  Scenario: Move an installed archive to a new path without repository access
    When I install the launcher snapshot from a local file
    And I update offline to a release that moves the asset HOGG
    Then the archived asset is available at the new HOGG path only

  Scenario: Repair an installed HOGG missing its recorded entry
    Given an installed launcher release whose asset HOGG is empty
    When I install the launcher snapshot from a local file
    Then the launcher installs the selected loose and archived bytes

  Scenario: Append an asset to an installed HOGG
    When I install the launcher snapshot from a local file
    And I update the installation with an additional archived asset
    Then the HOGG contains the original and appended assets

  Scenario: Reuse a nested PIGG when updating a HOGG
    When I install the launcher snapshot from a local file
    And I update with a new asset available only in a nested PIGG
    Then the HOGG contains the original and appended assets
    And the launcher preserves the source PIGG

  Scenario: Replace and remove assets in an installed HOGG
    Given the launcher snapshot also contains an obsolete archived asset
    When I install the launcher snapshot from a local file
    And I update the installation with a replacement and removal
    Then the HOGG contains only the updated asset

  Scenario: Install loose and archive destinations from split source HOGGs
    Given the launcher release is available in multiple source HOGGs
    When I install the launcher snapshot from those HOGGs with two workers
    Then the launcher installs the selected loose and archived bytes
    And the launcher creates the declared empty archive

  Scenario: Decode a compressed loose destination from a source HOGG
    Given the launcher snapshot also contains a compressed loose file
    And the launcher release is available in multiple source HOGGs
    When I install the launcher snapshot from those HOGGs with two workers
    Then the compressed loose file is installed as its decoded bytes

  Scenario Outline: Explain why a host that ignores byte ranges cannot be used
    Given the launcher release is available in multiple source HOGGs
    When I install from a host that ignores HOGG ranges with <format> output
    Then the launcher reports one ignored range error in <format> output
    And the launcher installs no game files

    Examples:
      | format |
      | text   |
      | JSON   |
