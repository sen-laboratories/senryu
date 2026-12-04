# New strings of the FileTypes of SEN

Localisation has low priority for now. These are the strings that SEN added to FileTypes, with their context and comment, so that they
are not lost when the catalogs are updated (`jam -q catkeys`, then the translators). The `.catkeys` files are not edited by hand: each has
a fingerprint of its source strings, and Haiku skips a catalog whose fingerprint does not match.

The signature of this FileTypes is `application/x-vnd.sen-labs.FileTypes` (the one of Haiku is `application/x-vnd.Haiku-FileTypes`), and the
catalogs are found by the signature: until the catalogs exist for the new signature (the signature in the header of every `.catkeys` file and in the
`DoCatalogs` rule of the Jamfile), it shows English only.

## Context "Attribute Window" (AttributeWindow.cpp)

| String | Comment |
|--------|---------|
| Searchable | The attribute is indexed on the volumes so that it can be queried. |
| Only numbers, times and strings can be indexed, so only these can be searchable. A boolean, a 16 bit number or a message cannot. | (tooltip of the checkbox when it is not available) |
| List of values | The value of the attribute is a list in one string, its values are separated by the separator. |
| Separator: | The character that separates the values of a list in one string. |
| Description: | What the attribute is, in a sentence: shown as the help of its field. |
| What the attribute is, in a sentence for the user. Programs show it as the help of the field. | (tooltip of the description field) |
| Only a string can hold a list of values in one text. Choose the type String. | (tooltip of the checkbox when it is not available) |
| No index possible | |
| The type of this attribute cannot be indexed, so it cannot be searchable. Choose a number, a string or a time. | |
| Index | (title of the question about the index) |
| The attribute is searchable now. Create its index on all volumes? Queries for an attribute without an index find nothing. | |
| The attribute is not searchable any more. Remove its index from all volumes? Queries for it will find nothing then. | |
| Leave the index | |
| Create index | |
| Remove index | |
| Could not change the index | |
| OK | (button of the message that the type cannot be indexed; new in this context, "Cancel" exists already) |

## Without new strings

- The list of attributes of a type shows the description of an attribute (`SEN:description`) as the tooltip of its row, and the names of
  searchable attributes (`SEN:searchable`: indexed on the volumes) in bold.
