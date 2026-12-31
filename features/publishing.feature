Feature: Explicit file ingestion and exact release authoring
  Publishers choose files beneath one asset tree and store independent versions.
  Release workspaces select those versions separately without following sources.

  Background:
    Given an asset tree and a separate release workspace sharing a file repository

  Scenario: Promote a pinned channel and keep its display declarations
    When I publish "first"
    And I publish "second"
    And I pin the live channel to the first empty release
    And I set display declarations for CLI channel "live" from a file
    And I assign the CLI channel "live" to "second"
    Then CLI channel "live" targets "second" with display declarations
    And the live channel pins the second empty release

  Scenario: Edit and clear an existing channel's display declarations
    When I publish "first"
    And I assign the CLI channel "live" to "first"
    And I set display declarations for CLI channel "live" from a file
    Then CLI channel "live" targets "first" with display declarations
    When I clear display declarations for CLI channel "live"
    Then CLI channel "live" targets "first" without display declarations

  Scenario: Store an asset before choosing it for a release
    Given an asset "Bin/Costume.bin" containing "original costume"
    When I add "Bin/Costume.bin" through the CLI
    Then the stored name is "bin/costume.bin"
    And the release selection is empty
    And no release has been published
    When I select the stored version
    And I publish "first"
    Then release "first" contains the selected exact version
    And the binary snapshot groups fingerprints by archive
    And verification checks 1 local versions and 0 external references

  Scenario: Publish a verified stream without an input path
    When I stream a manual directly into the shared repository
    Then the stored name is "manual/en.txt"
    And repository inventory retains the successful capture "manual/en.txt"
    And the release selection is empty
    When I select the stored version
    And I publish "manual"
    Then release "manual" contains the selected exact version
    And verification checks 1 local versions and 0 external references

  Scenario: Reuse only an explicitly requested unchanged asset
    Given an asset "bin/costume.bin" containing "original costume"
    When I add "bin/costume.bin" through the CLI
    And I add "bin/costume.bin" through the CLI
    Then the CLI reports cached reuse
    When I add "bin/costume.bin" without caching
    Then the CLI reports a fresh capture of the same version

  Scenario: A cached re-add refreshes persistent repository inventory
    Given an asset "bin/costume.bin" containing "original costume"
    When I add "bin/costume.bin" through the CLI
    And I remember its recorded repository addition
    And another tree adds "bin/costume.bin" containing "new costume"
    And I re-add "bin/costume.bin" through the original tree
    Then the cached re-add reuses the original version
    And repository inventory puts that version first without duplication
    And the release selection is empty

  Scenario: Successful inventory records survive a later tree-batch failure
    Given an asset "bin/first.bin" containing "first asset"
    And a malformed asset "bin/bad.texture"
    When I try adding "bin/first.bin" and "bin/bad.texture"
    Then the addition fails without success output
    And repository inventory retains the successful capture "bin/first.bin"
    And the release selection is empty
    When I add "bin/first.bin" through the CLI
    Then the CLI reports a fresh capture of the same version

  Scenario: Source changes require another explicit addition and selection
    Given an asset "bin/costume.bin" containing "original costume"
    When I add "bin/costume.bin" through the CLI
    And I select the stored version
    And I change "bin/costume.bin" to "new costume bytes"
    And I publish "unchangedselection"
    Then release "unchangedselection" contains the selected exact version
    When I add "bin/costume.bin" through the CLI
    Then a new independent version is stored
    And the release selection still contains the previous version
    When I select the stored version
    And I publish "updatedselection"
    Then release "updatedselection" contains the selected exact version

  Scenario: Publish selected identities after the source tree disappears
    Given an asset "bin/costume.bin" containing "original costume"
    When I add "bin/costume.bin" through the CLI
    And I select the stored version
    And I move the asset tree away
    And I publish "sourcefree"
    Then release "sourcefree" contains the selected exact version

  Scenario: Recover from a missing input without selection side effects
    Given an asset "bin/first.bin" containing "first asset"
    When I try adding "bin/first.bin" and "bin/missing.bin"
    Then the addition fails without success output
    And the failure confirms no public versions were written
    And the release selection is empty
    When I add "bin/first.bin" through the CLI
    Then the stored name is "bin/first.bin"

  Scenario: Reject directories and files outside the chosen tree
    Given an asset "bin/first.bin" containing "first asset"
    When I try adding the directory "bin"
    Then the addition fails without success output
    When I try adding a file outside the tree
    Then the addition fails without success output
    And the release selection is empty

  Scenario: Two independent trees share immutable storage
    Given an asset "bin/shared.bin" containing "first tree bytes"
    When I add "bin/shared.bin" through the CLI
    And another tree adds "bin/shared.bin" containing "second tree bytes"
    Then both exact versions remain readable in the shared repository

  Scenario: Omitted compression options restore automatic policy
    Given a compressible asset "bin/compress.bin"
    When I add "bin/compress.bin" with compression "never"
    Then the stored encoding is "raw"
    When I add "bin/compress.bin" through the CLI
    Then the stored encoding is "zlib"

  Scenario: Removing a selection retains independent file versions
    Given an asset "bin/costume.bin" containing "original costume"
    When I add "bin/costume.bin" through the CLI
    And I select the stored version
    And I remove the selected name
    And I publish "empty"
    Then the release selection is empty
    And the stored version remains readable

  Scenario: Import complete references without copying file data
    Given a published base release with the chosen asset
    When I initialize another workspace from that release
    Then the imported selection contains the exact base version
    And the imported workspace has no copied file metadata or objects
    And it has not published the imported release

  Scenario: Review a channel base before publishing an isolated draft
    Given a published base release with the chosen asset
    When I assign the CLI channel "live" to "base001"
    And I remove the asset from my shared draft
    And I start a separate draft from the reviewed live channel
    Then the separate draft contains the original asset
    And the shared draft still has my unpublished removal
    When I publish "empty"
    And I assign the CLI channel "live" to "empty"
    Then the old review cannot move the live channel back to "base001"
    And CLI channel "live" targets "empty" without display declarations

  Scenario: Revise a published snapshot and retain an independent copy
    Given a published base release with the chosen asset
    When I assign the CLI channel "live" to "base001"
    And I publish an independent copy "copy" of "base001"
    And I try to overwrite published release "base001"
    Then the CLI refuses the conflicting release operation
    When I change "bin/base.bin" to "updated base data"
    And I add "bin/base.bin" through the CLI
    And I select the stored version
    And I publish "next"
    And I request to edit release "base001"
    Then the release selection still contains the previous version
    When I select the stored version
    And I preview publication to "base001"
    Then release "base001" still contains the previous version
    When I publish "base001"
    Then release "base001" contains the selected exact version
    And CLI channel "live" targets "base001" without display declarations
    And copied release "copy" still contains the previous version

  Scenario: Reopening a snapshot protects unpublished draft changes
    Given a published base release with the chosen asset
    When I remove the selected name
    And I request to edit release "base001"
    Then the CLI refuses the conflicting release operation
    And the release selection is empty
    When I edit release "base001" and discard unpublished changes
    Then the imported selection contains the exact base version

  Scenario: Publish an unfamiliar exact version while offline
    Given an unfamiliar exact asset version
    When I select the stored version
    And I publish "offline"
    Then release "offline" contains the selected exact version
    And verification checks 0 local versions and 1 external references

  Scenario: Missing metadata is reported as unverified
    Given an asset "bin/costume.bin" containing "original costume"
    When I add "bin/costume.bin" through the CLI
    And I select the stored version
    And I publish "partial"
    And I remove the stored metadata
    Then verification checks 0 local versions and 1 external references
    And the verification output does not claim complete verification

  Scenario: Corrupt stored objects fail verification
    Given an asset "bin/costume.bin" containing "original costume"
    When I add "bin/costume.bin" through the CLI
    And I select the stored version
    And I publish "corrupt"
    And I corrupt the stored payload
    Then verification fails with an integrity error

  Scenario: Human manifest output is readable and JSON retains exact bytes
    Given an asset "bin/costume.bin" containing "original costume"
    When I add "bin/costume.bin" through the CLI
    And I select the stored version
    And I publish "readable"
    Then human show displays the full manifest with indentation
    And JSON show matches the published snapshot contents

  Scenario: Inspect and deliberately replace launch arguments
    Given a selected exact loose executable version
    When I set launch arguments to "--fullscreen", "Player One", ""
    Then inspecting launch settings preserves all three literal arguments
    When I clear launch settings
    Then inspecting launch settings has no executable or arguments

  Scenario: Store and publish an executable outside the asset tree
    Given an external executable "Game.EXE"
    When I add the external file directly
    Then the stored name is "game.exe"
    And the stored file is compressed with no header or placement
    And direct addition left tree and workspace state unchanged
    And the release selection is empty
    When I select the stored version as a loose file
    And I choose the stored executable as the entrypoint
    And I remove the external source
    And I publish "executable"
    Then release "executable" contains the selected exact version
    And release "executable" launches "game.exe"

  Scenario: Put a DLL at an explicit installation-relative path
    Given an external executable "Helper.DLL"
    When I add the external file directly as "Plugins/Helper.DLL"
    Then the stored name is "plugins/helper.dll"
    And the stored file is compressed with no header or placement
    And the release selection is empty

  Scenario: Direct re-additions retain independent versions without a cache
    Given an external executable "Game.EXE"
    When I add the external file directly
    And I add the external file directly
    Then the CLI reports a fresh capture of the same version
    When I change the external file
    And I add the external file directly
    Then both exact versions remain readable in the shared repository
    And repository inventory lists both exact versions newest first
    And direct addition left tree and workspace state unchanged

  Scenario: Capture an external file with explicit representation options
    Given an external executable "Repacked.DAT"
    When I add the external file with an explicit capture policy
    Then the stored name is "bin/repacked.bin"
    And the stored encoding is "raw"
    And the stored asset has a four-byte cached header
    And the release selection is empty

  Scenario: Compose one release from named private and public repositories
    Given named private and public file repositories
    When I store and select an executable from each named repository
    Then the private and public connections persist with public active
    When I publish "mixed"
    Then release "mixed" contains both repository selections
    And verification checks 2 local versions and 0 external references

  Scenario: Disconnecting a repository preserves exact selections and files
    Given named private and public file repositories
    When I store and select an executable from each named repository
    And I disconnect the inactive private repository
    Then both repository selections and stored versions remain
    When I publish "disconnected"
    Then release "disconnected" contains both repository selections
    And verification checks 1 local versions and 1 external references

  Scenario: Healthy public copies do not hide corrupt private output
    Given named private and public file repositories
    When I store and select an executable from each named repository
    And I add the same private executable to the public repository
    And I publish "duplicated"
    Then verification checks 2 local versions and 0 external references
    When I corrupt the inactive private repository copy
    Then verification fails with an integrity error

  Scenario: Trace the repositories serving an exact version
    Given an external executable "Repacked.DAT"
    When I add the external file with an explicit capture policy
    And I verify it using a payload mirror and two ordered fallbacks
    Then the mirror supplies the payload and the first fallback supplies metadata
    And the second fallback supplies the cached header
    And direct addition left tree and workspace state unchanged
